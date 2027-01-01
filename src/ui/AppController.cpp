#include "ui/AppController.hpp"

#include "core/JsonModels.hpp"
#include "lyrics/Lyrics.hpp"
#include "soundcloud/HttpClient.hpp"

#include <nlohmann/json.hpp>

#include <Windows.h>

#include <algorithm>
#include <cctype>
#include <chrono>
#include <cmath>
#include <exception>
#include <filesystem>
#include <fstream>
#include <thread>
#include <vector>

#ifndef ASWAIN_VERSION
#define ASWAIN_VERSION "0.0.8"
#endif

namespace our::ui {

namespace {

std::filesystem::path updateTempDir() {
    std::error_code ec;
    auto base = std::filesystem::temp_directory_path(ec);
    if (ec || base.empty()) {
        base = std::filesystem::current_path(ec);
    }
    return base / "aswain-update";
}

void cleanupUpdateTempDir() {
    std::error_code ec;
    std::filesystem::remove_all(updateTempDir(), ec);
}

std::string sanitizeFilenameUtf8(std::string_view raw) {
    std::string out;
    out.reserve(raw.size());
    for (unsigned char ch : raw) {
        if (ch < 32 || ch == '<' || ch == '>' || ch == ':' || ch == '"' ||
            ch == '/' || ch == '\\' || ch == '|' || ch == '?' || ch == '*') {
            out.push_back('_');
        } else {
            out.push_back(static_cast<char>(ch));
        }
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '.')) {
        out.pop_back();
    }
    if (out.empty()) {
        return "aswain Track";
    }
    if (out.size() > 140) {
        out.resize(140);
    }
    return out;
}

std::filesystem::path pathFromUtf8(std::string_view utf8) {
    return std::filesystem::path(std::u8string(
        reinterpret_cast<const char8_t*>(utf8.data()),
        reinterpret_cast<const char8_t*>(utf8.data() + utf8.size())));
}

std::string toLowerAscii(std::string_view s) {
    std::string out(s);
    for (char& c : out) {
        c = static_cast<char>(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool looksLikeSoundCloudUrl(std::string_view q) {
    const std::string lower = toLowerAscii(q);
    return lower.find("soundcloud.com/") != std::string::npos;
}

std::string repeatModeToString(core::RepeatMode mode) {
    switch (mode) {
        case core::RepeatMode::All: return "all";
        case core::RepeatMode::One: return "one";
        default: return "off";
    }
}

std::string playbackStateToString(audio::PlaybackState state) {
    switch (state) {
        case audio::PlaybackState::Buffering: return "buffering";
        case audio::PlaybackState::Playing: return "playing";
        case audio::PlaybackState::Paused: return "paused";
        case audio::PlaybackState::Ended: return "ended";
        case audio::PlaybackState::Error: return "error";
        default: return "idle";
    }
}

std::string formatCodecLabel(const soundcloud::ResolvedStream& resolved) {
    if (resolved.protocol == "file") {
        return resolved.mimeType.find("mp4") != std::string::npos
                   ? "Offline M4A · 44.1 kHz"
                   : "Offline MP3 · 44.1 kHz";
    }
    if (resolved.mimeType.find("mp4") != std::string::npos) {
        return "HLS AAC · 44.1 kHz";
    }
    if (resolved.protocol == "hls") {
        return "HLS MP3 · 44.1 kHz";
    }
    return "MP3 · 44.1 kHz";
}

nlohmann::json contextToJson(const PlaybackContext& ctx) {
    if (ctx.title.empty() && ctx.urn.empty() && ctx.id <= 0) {
        return nullptr;
    }
    return nlohmann::json{
        {"kind", ctx.kind},
        {"id", ctx.id},
        {"urn", ctx.urn},
        {"title", ctx.title},
        {"permalinkUrl", ctx.permalinkUrl},
    };
}

nlohmann::json customMixToUiJson(const soundcloud::CustomMixEntry& entry) {
    nlohmann::json seedsArr = nlohmann::json::array();
    for (const auto& s : entry.seeds) {
        seedsArr.push_back(core::trackToJson(s));
    }
    nlohmann::json tracksArr = nlohmann::json::array();
    for (const auto& t : entry.tracks) {
        tracksArr.push_back(core::trackToJson(t));
    }
    return nlohmann::json{
        {"id", entry.id},
        {"title", entry.title},
        {"query", entry.query},
        {"artworkUrl", entry.artworkUrl},
        {"createdAtSec", entry.createdAtSec},
        {"saved", entry.saved},
        {"seeds", std::move(seedsArr)},
        {"tracks", std::move(tracksArr)},
    };
}

std::string normalizeAppVersion(std::string_view raw) {
    size_t i = 0;
    while (i < raw.size() && !std::isdigit(static_cast<unsigned char>(raw[i]))) {
        ++i;
    }
    std::string out;
    while (i < raw.size() && (std::isdigit(static_cast<unsigned char>(raw[i])) || raw[i] == '.')) {
        out.push_back(raw[i++]);
    }
    while (!out.empty() && out.back() == '.') {
        out.pop_back();
    }
    return out;
}

int compareAppVersions(std::string_view a, std::string_view b) {
    auto parse = [](std::string_view s) {
        std::vector<int> parts;
        size_t i = 0;
        while (i <= s.size()) {
            size_t dot = s.find('.', i);
            if (dot == std::string_view::npos) {
                dot = s.size();
            }
            int v = 0;
            for (size_t k = i; k < dot; ++k) {
                if (std::isdigit(static_cast<unsigned char>(s[k]))) {
                    v = v * 10 + (s[k] - '0');
                }
            }
            parts.push_back(v);
            if (dot >= s.size()) {
                break;
            }
            i = dot + 1;
        }
        return parts;
    };
    const auto pa = parse(a);
    const auto pb = parse(b);
    const size_t n = std::max(pa.size(), pb.size());
    for (size_t i = 0; i < n; ++i) {
        const int x = i < pa.size() ? pa[i] : 0;
        const int y = i < pb.size() ? pb[i] : 0;
        if (x != y) {
            return x > y ? 1 : -1;
        }
    }
    return 0;
}

}  // namespace

AppController::AppController()
    : paths_(platform::getAppPaths()),
      settingsStore_(paths_.settingsFile),
      cache_(paths_.cacheDir, 128ULL * 1024ULL * 1024ULL),
      sessionStore_(
          paths_.sessionFile,
          paths_.historyFile,
          paths_.recentMixesFile,
          paths_.queueFile,
          paths_.statsFile,
          paths_.offlineIndexFile,
          paths_.wavePrefsFile,
          paths_.playbackStateFile,
          paths_.customMixesFile,
          paths_.accountsFile),
      scClient_(cache_, sessionStore_, &bypassProxy_),
      audio_(scClient_.httpMut()),
      settings_(settingsStore_.load()) {
    cache_.setMaxBytes(static_cast<uint64_t>(settings_.cacheMaxMb) * 1024ULL * 1024ULL);
    cleanupUpdateTempDir();
    scClient_.setAuthRefreshedCallback([this](const std::string& token, const std::string& refresh) {
        handleAuthRefreshed(token, refresh);
    });

    sessionStartEpochSec_ = std::chrono::duration_cast<std::chrono::seconds>(
                                std::chrono::system_clock::now().time_since_epoch())
                                .count();
    uiViewDetails_ = settings_.language == "ru" ? "В главном меню" : "Main menu";
    uiViewState_ = settings_.language == "ru" ? "Обзор и миксы" : "Discover & mixes";

    bypassProxy_.start();
    bypassProxy_.configure(
        soundcloud::networkModeFromString(settings_.networkMode),
        settings_.customProxy);
    bypassProxy_.setStatusCallback([this](const soundcloud::NetworkStatus& st) {
        emitNetworkStatus(st);
    });

    audio_.setVolume(settings_.volume);
    audio_.setMuted(settings_.muted);
    audio_.setBoostPercent(settings_.boostPercent);
    if (settings_.eqPreset == "custom") {
        audio_.setEqBandsDb(settings_.eqBandsDb, true);
    } else {
        audio_.setEqPreset(audio::eqPresetFromString(settings_.eqPreset));
        settings_.eqBandsDb = audio_.eqBandsDb();
    }
    audio_.setPlaybackSpeed(settings_.playbackSpeed);
    audio_.setPreservePitch(settings_.preservePitch);
    audio_.setReverbPercent(settings_.reverbPercent);
    audio_.setNormalizeVolume(settings_.normalizeVolume);
    audio_.setCrossfadeSeconds(settings_.crossfadeSeconds);
    if (!settings_.audioDeviceId.empty()) {
        audio_.setOutputDevice(settings_.audioDeviceId);
    }

    discord_.setEnabled(settings_.discordRpc);
    discord_.setClientId(settings_.discordClientId);

    audio_.setOnCrossfadeNeeded([this]() {
        postTask([this]() {
            if (shuttingDown_.load()) return;
            if (auto next = queue_.next(false)) {
                emitQueueState();
                playTrackObject(*next, true);
                postTask([this]() { maybeRefillWaveQueue(); });
            }
        });
    });

    audio_.setOnTrackEnded([this]() {
        postTask([this]() {
            if (auto next = queue_.next(false)) {
                playTrackObject(*next);
                emitQueueState();
                postTask([this]() { maybeRefillWaveQueue(); });
            } else {
                {
                    std::scoped_lock lock(activeTrackMutex_);
                    activeTrack_.reset();
                    lastExtState_ = audio::PlaybackState::Ended;
                    pushDiscordPresenceLocked(std::nullopt, audio::PlaybackState::Ended, 0.0, 0.0);
                }
                SmtcStateFn stFn;
                {
                    std::scoped_lock lock(cbMutex_);
                    stFn = smtcState_;
                }
                if (stFn) stFn(false, false, 0.0, 0.0);
            }
        });
    });

    for (int i = 0; i < 3; ++i) {
        workers_.emplace_back([this]() { workerLoop(); });
    }
    progressThread_ = std::thread([this]() { progressLoop(); });
}

AppController::~AppController() {
    scClient_.setAuthRefreshedCallback({});
    persistQueueState();
    persistPlaybackState();
    shuttingDown_.store(true);
    streamCancelFlag_.store(true);
    discord_.clearActivity();
    audio_.stop();
    bypassProxy_.stop();
    taskCv_.notify_all();
    for (auto& w : workers_) {
        if (w.joinable()) {
            w.join();
        }
    }
    if (progressThread_.joinable()) {
        progressThread_.join();
    }
}

void AppController::setCallbacks(
    EmitEnvelopeFn emitEnvelope,
    OpenAuthFn openAuth,
    ClearCookiesFn clearCookies,
    OpenExternalFn openExternal,
    MediaKeysToggleFn mediaKeysToggle,
    SmtcTrackFn smtcTrack,
    SmtcStateFn smtcState,
    BrowserApiFn browserApi,
    WindowCmdFn windowCmd,
    CopyTextFn copyText,
    CustomHotkeysFn customHotkeys,
    UpdateAuthCookiesFn updateAuthCookies) {
    std::scoped_lock lock(cbMutex_);
    emitEnvelope_ = std::move(emitEnvelope);
    openAuth_ = std::move(openAuth);
    clearCookies_ = std::move(clearCookies);
    openExternal_ = std::move(openExternal);
    mediaKeysToggle_ = std::move(mediaKeysToggle);
    smtcTrack_ = std::move(smtcTrack);
    smtcState_ = std::move(smtcState);
    browserApi_ = std::move(browserApi);
    windowCmd_ = std::move(windowCmd);
    copyText_ = std::move(copyText);
    customHotkeys_ = std::move(customHotkeys);
    updateAuthCookies_ = std::move(updateAuthCookies);
}

core::AppSettings AppController::settings() const {
    std::scoped_lock lock(settingsMutex_);
    return settings_;
}

void AppController::saveWindowSize(int width, int height) {
    std::scoped_lock lock(settingsMutex_);
    if (width >= 900 && height >= 600) {
        settings_.windowWidth = width;
        settings_.windowHeight = height;
        settingsStore_.save(settings_);
    }
}

void AppController::postTask(std::function<void()> task) {
    if (shuttingDown_.load()) {
        return;
    }
    {
        std::scoped_lock lock(taskMutex_);
        tasks_.push_back(std::move(task));
    }
    taskCv_.notify_one();
}

void AppController::workerLoop() {
    for (;;) {
        std::function<void()> task;
        {
            std::unique_lock lock(taskMutex_);
            taskCv_.wait(lock, [this]() {
                return shuttingDown_.load() || !tasks_.empty();
            });
            if (shuttingDown_.load() && tasks_.empty()) {
                return;
            }
            task = std::move(tasks_.front());
            tasks_.pop_front();
        }
        if (task) {
            try {
                task();
            } catch (const std::exception& e) {
                emitToast("error", e.what());
            } catch (...) {
                emitToast("error", "Unexpected background error");
            }
        }
    }
}

void AppController::progressLoop() {
    int tickCount = 0;
    bool hadNonZeroSpectrum = false;
    audio::PlaybackState lastEmittedProgState = audio::PlaybackState::Idle;
    int64_t lastEmittedPosDeciSec = -1;
    int64_t lastEmittedDurDeciSec = -1;
    int64_t lastEmittedBufDeciSec = -1;
    std::string lastEmittedErrMsg;

    while (!shuttingDown_.load()) {
        const bool winVisible = uiWindowVisible_.load(std::memory_order_relaxed);
        const bool inNow = winVisible && uiInNowView_.load(std::memory_order_relaxed);
#ifdef SOUNDLINE_ENABLE_DJ_MIX
        const bool djActive = audio_.isDjMode();
        const bool inDj = winVisible && (uiInDjView_.load(std::memory_order_relaxed) || djActive);
#else
        constexpr bool djActive = false;
        constexpr bool inDj = false;
#endif
        const bool playingHint = (lastEmittedProgState == audio::PlaybackState::Playing ||
                                  lastEmittedProgState == audio::PlaybackState::Buffering ||
                                  djActive);
        const int sleepMs = !winVisible ? 400 : (inDj ? 45 : (!playingHint ? 220 : (inNow ? 85 : 140)));
        std::this_thread::sleep_for(std::chrono::milliseconds(sleepMs));
        if (shuttingDown_.load()) {
            break;
        }
        try {
            if (authRetryPending_.load(std::memory_order_relaxed)) {
                const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count();
                if (nowMs >= authRetryAtMs_.load(std::memory_order_relaxed) &&
                    !authVerifyBusy_.exchange(true)) {
                    authRetryPending_.store(false);
                    postTask([this]() { verifySavedSession(); });
                }
            }
#ifdef SOUNDLINE_ENABLE_DJ_MIX
            if (inDj) {
                const auto dp = audio_.djProgress();
                auto deckJson = [](const audio::DjDeckProgress& d) {
                    return nlohmann::json{
                        {"loaded", d.loaded},
                        {"playing", d.playing},
                        {"state", playbackStateToString(d.state)},
                        {"positionSec", d.positionSec},
                        {"durationSec", d.durationSec},
                        {"bufferedSec", d.bufferedSec},
                        {"cueSec", d.cueSec},
                        {"tempoRatio", d.tempoRatio},
                        {"preservePitch", d.preservePitch},
                        {"fader", d.fader},
                        {"trim", d.trim},
                        {"eqLowDb", d.eqLowDb},
                        {"eqMidDb", d.eqMidDb},
                        {"eqHighDb", d.eqHighDb},
                        {"filterNorm", d.filterNorm},
                        {"vuLevel", d.vuLevel},
                        {"errorMessage", d.errorMessage},
                    };
                };
                emit("djProgress", {
                    {"active", dp.active},
                    {"crossfader", dp.crossfader},
                    {"sharpCut", dp.sharpCut},
                    {"deckA", deckJson(dp.deckA)},
                    {"deckB", deckJson(dp.deckB)},
                });
            }
#endif
            const int64_t nowSec = std::chrono::duration_cast<std::chrono::seconds>(
                                       std::chrono::system_clock::now().time_since_epoch())
                                       .count();
            const int64_t prevCheck = lastTastePeriodicCheckSec_.load(std::memory_order_relaxed);
            if (prevCheck == 0 || (nowSec - prevCheck) >= 60) {
                lastTastePeriodicCheckSec_.store(nowSec, std::memory_order_relaxed);
                if (scClient_.isTasteRefreshDue(soundcloud::SoundCloudClient::kTasteRefreshIntervalSec) &&
                    !tasteSyncBusy_.exchange(true)) {
                    postTask([this]() {
                        syncTasteAndEmit(false);
                        tasteSyncBusy_.store(false);
                    });
                }
            }

            const bool emitProgressTick = !inNow || ((tickCount % 2) == 0);
            ++tickCount;
            audio::PlaybackState curState = lastEmittedProgState;
            if (emitProgressTick) {
                const auto p = audio_.progress();
                curState = p.state;
                if (p.state == audio::PlaybackState::Playing) {
                    consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
                } else if (p.state == audio::PlaybackState::Error) {
                    const uint64_t curGen = playGeneration_.load(std::memory_order_relaxed);
                    if (curGen != 0 && lastHandledErrorGen_.exchange(curGen) != curGen) {
                        const int errStreak = consecutiveTrackErrors_.fetch_add(1) + 1;
                        if (errStreak <= 3 && queue_.remainingCount() > 0 && !shuttingDown_.load()) {
                            const std::string errNote = p.errorMessage;
                            postTask([this, errNote]() {
                                if (shuttingDown_.load()) return;
                                if (auto next = queue_.next(false)) {
                                    emitToast("info",
                                        settings().language == "ru"
                                            ? "Трек недоступен — включаем следующий"
                                            : ("Track unavailable, skipping next" + (errNote.empty() ? "" : (" (" + errNote + ")"))));
                                    playTrackObject(*next);
                                    emitQueueState();
                                    postTask([this]() { maybeRefillWaveQueue(); });
                                }
                            });
                        }
                    }
                }
                if (p.state != audio::PlaybackState::Idle) {
                    const int64_t posDeci = static_cast<int64_t>(std::llround(p.positionSec * 10.0));
                    const int64_t durDeci = static_cast<int64_t>(std::llround(p.durationSec * 10.0));
                    const int64_t bufDeci = static_cast<int64_t>(std::llround(p.bufferedSec * 10.0));
                    const bool changed = (p.state != lastEmittedProgState) ||
                                         (posDeci != lastEmittedPosDeciSec) ||
                                         (durDeci != lastEmittedDurDeciSec) ||
                                         (bufDeci != lastEmittedBufDeciSec) ||
                                         (p.errorMessage != lastEmittedErrMsg);
                    if (winVisible && (changed || p.state == audio::PlaybackState::Playing)) {
                        lastEmittedProgState = p.state;
                        lastEmittedPosDeciSec = posDeci;
                        lastEmittedDurDeciSec = durDeci;
                        lastEmittedBufDeciSec = bufDeci;
                        lastEmittedErrMsg = p.errorMessage;
                        emit("playbackProgress", {
                            {"state", playbackStateToString(p.state)},
                            {"positionSec", p.positionSec},
                            {"durationSec", p.durationSec},
                            {"bufferedSec", p.bufferedSec},
                            {"errorMessage", p.errorMessage},
                        });
                    } else if (p.state != lastEmittedProgState) {
                        lastEmittedProgState = p.state;
                    }
                } else {
                    lastEmittedProgState = audio::PlaybackState::Idle;
                }
                if ((tickCount % (inNow ? 9 : 4)) == 0 || p.state != lastExtState_) {
                    updateExternalIntegrations(p);
                }
                if (p.state == audio::PlaybackState::Playing && (tickCount % (winVisible ? (inNow ? 120 : 45) : 15)) == 0) {
                    persistPlaybackState();
                }
            }
            if (inNow && (curState == audio::PlaybackState::Playing || hadNonZeroSpectrum)) {
                const auto bars = audio_.spectrumBands();
                bool anyNonZero = false;
                for (float v : bars) {
                    if (v > 0.002f) {
                        anyNonZero = true;
                        break;
                    }
                }
                if (anyNonZero || hadNonZeroSpectrum) {
                    hadNonZeroSpectrum = anyNonZero;
                    emit("spectrumUpdated", {{"bars", bars}});
                }
            } else {
                hadNonZeroSpectrum = false;
            }
        } catch (...) {
        }
    }
}

void AppController::pushDiscordPresenceLocked(
    const std::optional<core::Track>& tr,
    audio::PlaybackState state,
    double posSec,
    double durSec) {
    platform::DiscordPresenceState ds;
    ds.active = true;
    ds.sessionStartEpochSec = sessionStartEpochSec_;
    ds.viewDetails = uiViewDetails_;
    ds.viewState = uiViewState_;

    const bool isPlaying = (state == audio::PlaybackState::Playing || state == audio::PlaybackState::Buffering);
    const bool isPaused = (state == audio::PlaybackState::Paused);
    ds.preferMenuContext = (isPaused && uiViewId_ != "now");
    if (tr && (isPlaying || isPaused)) {
        ds.hasTrack = true;
        ds.playing = isPlaying;
        ds.paused = isPaused;
        ds.title = tr->title;
        ds.artist = tr->artistName;
        ds.contextTitle = activeContext_.title;
        ds.artworkUrl = tr->artworkUrl;
        ds.permalinkUrl = tr->permalinkUrl;
        ds.positionMs = static_cast<int64_t>(std::max(0.0, posSec) * 1000.0);
        ds.durationMs = durSec > 0.0
                            ? static_cast<int64_t>(durSec * 1000.0)
                            : tr->durationMs;
    } else {
        ds.hasTrack = false;
        ds.playing = false;
        ds.paused = false;
    }
    discord_.updateActivity(ds);
}

void AppController::updateExternalIntegrations(const audio::PlaybackProgress& p) {
    std::optional<core::Track> tr;
    bool stateChanged = false;
    bool trackChanged = false;
    {
        std::scoped_lock lock(activeTrackMutex_);
        tr = activeTrack_;
        const int64_t tid = tr ? tr->id : 0;
        stateChanged = (p.state != lastExtState_);
        trackChanged = (tid != lastExtTrackId_);
        lastExtState_ = p.state;
        lastExtTrackId_ = tid;
        if (stateChanged || trackChanged) {
            pushDiscordPresenceLocked(tr, p.state, p.positionSec, p.durationSec);
        }
    }

    const bool isPlaying = (p.state == audio::PlaybackState::Playing || p.state == audio::PlaybackState::Buffering);
    const bool isPaused = (p.state == audio::PlaybackState::Paused);

    SmtcStateFn stFn;
    {
        std::scoped_lock lock(cbMutex_);
        stFn = smtcState_;
    }
    if (stFn && (stateChanged || trackChanged || isPlaying)) {
        stFn(isPlaying, isPaused, p.positionSec, p.durationSec);
    }
}

void AppController::emitNetworkStatus(const soundcloud::NetworkStatus& st) {
    emit("networkStatus", {
        {"mode", st.mode},
        {"bypassActive", st.bypassActive},
        {"customProxyActive", st.customProxyActive},
        {"checked", st.checked},
        {"soundcloudOk", st.soundcloudOk},
        {"apiOk", st.apiOk},
        {"cdnOk", st.cdnOk},
        {"latencyMs", st.latencyMs},
        {"summary", st.summary},
    });
}

void AppController::emit(std::string_view eventName, const nlohmann::json& payload) {
    EmitEnvelopeFn fn;
    {
        std::scoped_lock lock(cbMutex_);
        fn = emitEnvelope_;
    }
    if (fn) {
        nlohmann::json envelope{
            {"event", eventName},
            {"payload", payload},
        };
        fn(core::safeJsonDump(envelope));
    }
}

void AppController::emitToast(std::string_view level, std::string_view message, std::string_view actionUrl) {
    nlohmann::json p{{"level", level}, {"message", message}};
    if (!actionUrl.empty()) {
        p["actionUrl"] = actionUrl;
    }
    emit("toast", p);
}

void AppController::handleWebMessage(std::string_view rawJson) {
    nlohmann::json msg;
    try {
        msg = nlohmann::json::parse(rawJson);
    } catch (...) {
        return;
    }
    if (!msg.is_object()) {
        return;
    }
    const std::string action = msg.value("action", "");
    const nlohmann::json payload = msg.contains("payload") ? msg["payload"] : nlohmann::json::object();

    if (action == "init") {
        postTask([this]() { handleBootstrap(); });
    } else if (action == "signIn") {
        emit("authModalState", {{"open", true}});
        OpenAuthFn fn;
        {
            std::scoped_lock lock(cbMutex_);
            fn = openAuth_;
        }
        if (fn) fn("https://soundcloud.com/signin");
    } else if (action == "openBrowserCheck") {
        const std::string checkUrl = payload.value("url", "https://soundcloud.com/discover");
        OpenAuthFn fn;
        {
            std::scoped_lock lock(cbMutex_);
            fn = openAuth_;
        }
        if (fn) fn(checkUrl);
    } else if (action == "checkNetwork") {
        postTask([this]() { (void)bypassProxy_.runConnectivityCheck(); });
    } else if (action == "checkUpdate") {
        postTask([this]() { checkForUpdates(true); });
    } else if (action == "downloadUpdate") {
        postTask([this]() { downloadUpdate(); });
    } else if (action == "installUpdate") {
        postTask([this]() { installUpdate(); });
    } else if (action == "reportUiContext") {
        handleReportUiContext(payload);
    } else if (action == "signInWithToken") {
        std::string token = payload.value("token", "");
        while (!token.empty() && (token.front() == ' ' || token.front() == '"' || token.front() == '\r' || token.front() == '\n')) {
            token.erase(token.begin());
        }
        while (!token.empty() && (token.back() == ' ' || token.back() == '"' || token.back() == '\r' || token.back() == '\n')) {
            token.pop_back();
        }
        if (token.empty()) {
            emitToast("error", settings().language == "ru" ? "Введите непустой OAuth-токен" : "Enter a valid OAuth token");
            return;
        }
        onAuthSuccess(token, {});
    } else if (action == "signOut") {
        postTask([this]() {
            authRetryPending_.store(false);
            authRetryAttempt_.store(0);
            scClient_.clearSession();
            {
                std::scoped_lock lock(userMutex_);
                currentUser_.reset();
            }
            ClearCookiesFn clearFn;
            {
                std::scoped_lock lock(cbMutex_);
                clearFn = clearCookies_;
            }
            if (clearFn) clearFn();
            emitAuthState();
            handleDiscover(true);
        });
    } else if (action == "addAccount") {
        handleAddAccount();
    } else if (action == "switchAccount") {
        const int64_t userId = payload.value("userId", int64_t{0});
        postTask([this, userId]() { handleSwitchAccount(userId); });
    } else if (action == "removeAccount") {
        const int64_t userId = payload.value("userId", int64_t{0});
        postTask([this, userId]() { handleRemoveAccount(userId); });
    } else if (action == "loadDiscover") {
        const bool force = payload.value("force", false);
        postTask([this, force]() { handleDiscover(force); });
    } else if (action == "loadStream") {
        const std::string nextHref = payload.value("nextHref", "");
        const bool forceRefresh = payload.value("forceRefresh", false);
        postTask([this, nextHref, forceRefresh]() { handleStream(nextHref, forceRefresh); });
    } else if (action == "loadWave") {
        const bool append = payload.value("append", false);
        const int64_t seedTrackId = payload.value("seedTrackId", int64_t{0});
        const bool forceRefresh = payload.value("forceRefresh", false);
        const std::string waveMode = payload.value("waveMode", std::string{});
        std::vector<int64_t> uiExcludeIds;
        if (payload.contains("excludeIds") && payload["excludeIds"].is_array()) {
            for (const auto& v : payload["excludeIds"]) {
                if (v.is_number_integer()) {
                    const int64_t eid = v.get<int64_t>();
                    if (eid > 0) uiExcludeIds.push_back(eid);
                }
            }
        }
        postTask([this, append, seedTrackId, forceRefresh, uiExcludeIds = std::move(uiExcludeIds), waveMode]() {
            handleLoadWave(append, seedTrackId, forceRefresh, uiExcludeIds, waveMode);
        });
    } else if (action == "startWave") {
        const int64_t seedTrackId = payload.value("seedTrackId", int64_t{0});
        const std::string waveMode = payload.value("waveMode", std::string{});
        postTask([this, seedTrackId, waveMode]() { handleStartWave(seedTrackId, waveMode); });
    } else if (action == "loadLikes") {
        const std::string nextHref = payload.value("nextHref", "");
        postTask([this, nextHref]() { handleLikes(nextHref); });
    } else if (action == "loadLibrary") {
        postTask([this]() { handleLibrary(); });
    } else if (action == "loadHistory") {
        postTask([this]() { handleHistory(); });
    } else if (action == "clearHistory") {
        postTask([this]() { handleClearHistory(); });
    } else if (action == "loadPlaylist") {
        const int64_t id = payload.value("id", int64_t{0});
        const std::string urn = payload.value("urn", "");
        const std::string permalinkUrl = payload.value("permalinkUrl", "");
        postTask([this, id, urn, permalinkUrl]() { handlePlaylist(id, urn, permalinkUrl); });
    } else if (action == "playPlaylist") {
        const int64_t id = payload.value("id", int64_t{0});
        const std::string urn = payload.value("urn", "");
        const std::string permalinkUrl = payload.value("permalinkUrl", "");
        postTask([this, id, urn, permalinkUrl]() { handlePlayPlaylist(id, urn, permalinkUrl); });
    } else if (action == "loadArtist") {
        const int64_t id = payload.value("id", int64_t{0});
        if (id > 0) {
            postTask([this, id]() { handleArtist(id); });
        }
    } else if (action == "startStation") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (trackId > 0) {
            postTask([this, trackId]() { handleStartStation(trackId); });
        }
    } else if (action == "loadRelated") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (trackId > 0) {
            postTask([this, trackId]() { handleLoadRelated(trackId); });
        }
    } else if (action == "searchMixCandidates") {
        const std::string query = payload.value("query", "");
        postTask([this, query]() { handleSearchMixCandidates(query); });
    } else if (action == "generateCustomMix") {
        const std::string query = payload.value("query", "");
        const std::string customTitle = payload.value("title", "");
        const bool autoPlay = payload.value("autoPlay", false);
        const bool shuffleOrder = payload.value("rebuild", false);
        std::vector<int64_t> seedIds;
        if (payload.contains("seedTrackIds") && payload["seedTrackIds"].is_array()) {
            for (const auto& v : payload["seedTrackIds"]) {
                if (v.is_number_integer()) {
                    const int64_t sid = v.get<int64_t>();
                    if (sid > 0) seedIds.push_back(sid);
                }
            }
        }
        std::vector<int64_t> excludeIds;
        if (payload.contains("excludeTrackIds") && payload["excludeTrackIds"].is_array()) {
            for (const auto& v : payload["excludeTrackIds"]) {
                if (v.is_number_integer()) {
                    const int64_t eid = v.get<int64_t>();
                    if (eid > 0) excludeIds.push_back(eid);
                }
            }
        }
        postTask([this, query, seedIds = std::move(seedIds), customTitle, autoPlay, excludeIds = std::move(excludeIds), shuffleOrder]() {
            handleGenerateCustomMix(query, seedIds, customTitle, autoPlay, excludeIds, shuffleOrder);
        });
    } else if (action == "syncTasteProfile") {
        postTask([this]() { syncTasteAndEmit(true); });
    } else if (action == "saveCustomMix") {
        const std::string id = payload.value("id", "");
        const std::string title = payload.value("title", "");
        if (!id.empty()) {
            postTask([this, id, title]() { handleSaveCustomMix(id, title); });
        }
    } else if (action == "deleteSavedCustomMix") {
        const std::string id = payload.value("id", "");
        if (!id.empty()) {
            postTask([this, id]() { handleDeleteSavedCustomMix(id); });
        }
    } else if (action == "deleteCustomMixHistory") {
        const std::string id = payload.value("id", "");
        if (!id.empty()) {
            postTask([this, id]() { handleDeleteCustomMixHistory(id); });
        }
    } else if (action == "clearCustomMixHistory") {
        postTask([this]() { handleClearCustomMixHistory(); });
    } else if (action == "playCustomMix") {
        const std::string id = payload.value("id", "");
        const size_t startIndex = payload.value("startIndex", size_t{0});
        const bool shuffle = payload.value("shuffle", false);
        if (!id.empty()) {
            postTask([this, id, startIndex, shuffle]() { handlePlayCustomMix(id, startIndex, shuffle); });
        }
    } else if (action == "loadTrackExtras") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (trackId > 0) {
            postTask([this, trackId]() { handleLoadTrackExtras(trackId); });
        }
    } else if (action == "loadComments") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const std::string nextHref = payload.value("nextHref", "");
        if (trackId > 0) {
            postTask([this, trackId, nextHref]() { handleLoadComments(trackId, nextHref); });
        }
    } else if (action == "search") {
        const std::string query = payload.value("query", "");
        const std::string category = payload.value("category", "tracks");
        const std::string nextHref = payload.value("nextHref", "");
        postTask([this, query, category, nextHref]() { handleSearch(query, category, nextHref); });
    } else if (action == "searchSuggestions") {
        const std::string query = payload.value("query", "");
        if (!query.empty()) {
            postTask([this, query]() { handleSearchSuggestions(query); });
        }
    } else if (action == "playList") {
        std::vector<core::Track> tracks;
        if (payload.contains("tracks") && payload["tracks"].is_array()) {
            tracks.reserve(payload["tracks"].size());
            for (const auto& item : payload["tracks"]) {
                const int64_t id = item.value("id", int64_t{0});
                if (id <= 0) continue;
                if (auto cached = scClient_.getCachedTrack(id)) {
                    cached->liked = item.value("liked", cached->liked);
                    cached->reposted = item.value("reposted", cached->reposted);
                    tracks.push_back(std::move(*cached));
                } else {
                    core::Track t;
                    t.id = id;
                    t.title = item.value("title", "");
                    t.artistName = item.value("artistName", "");
                    t.artistId = item.value("artistId", int64_t{0});
                    t.artworkUrl = item.value("artworkUrl", "");
                    t.waveformUrl = item.value("waveformUrl", "");
                    t.permalinkUrl = item.value("permalinkUrl", "");
                    t.durationMs = item.value("durationMs", int64_t{0});
                    t.fullDurationMs = item.value("fullDurationMs", t.durationMs);
                    t.policy = item.value("policy", "");
                    t.liked = item.value("liked", false);
                    t.reposted = item.value("reposted", false);
                    t.isSnipped = item.value("isSnipped", false);
                    tracks.push_back(std::move(t));
                }
            }
        }
        const int startIdx = payload.value("startIndex", 0);
        const bool hasExplicitShuffle = payload.contains("shuffle") && payload["shuffle"].is_boolean();
        const bool requestedShuffle = hasExplicitShuffle ? payload.value("shuffle", false) : false;
        PlaybackContext ctx;
        core::Playlist mixMeta;
        if (payload.contains("context") && payload["context"].is_object()) {
            const auto& cj = payload["context"];
            ctx.kind = cj.value("kind", "");
            ctx.id = cj.value("id", int64_t{0});
            ctx.urn = cj.value("urn", "");
            ctx.title = cj.value("title", "");
            ctx.permalinkUrl = cj.value("permalinkUrl", "");

            mixMeta.id = ctx.id;
            mixMeta.urn = ctx.urn;
            mixMeta.title = ctx.title;
            mixMeta.permalinkUrl = ctx.permalinkUrl;
            mixMeta.artworkUrl = cj.value("artworkUrl", "");
            mixMeta.description = cj.value("description", "");
            mixMeta.creatorName = cj.value("creatorName", "");
            mixMeta.trackingFeatureName = cj.value("trackingFeatureName", "");
            mixMeta.trackCount = cj.value("trackCount", static_cast<int>(tracks.size()));
            mixMeta.isMix = (ctx.kind == "mix");
            mixMeta.isAlbum = (ctx.kind == "album");
        }
        if (!tracks.empty()) {
            consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
            postTask([this, tracks = std::move(tracks), startIdx, hasExplicitShuffle, requestedShuffle, ctx = std::move(ctx), mixMeta = std::move(mixMeta)]() mutable {
                if (hasExplicitShuffle) {
                    queue_.setShuffle(requestedShuffle);
                }
                if (ctx.urn.rfind("local:custom_mix:", 0) != 0 &&
                    (ctx.kind == "mix" || ctx.kind == "playlist" || ctx.kind == "album") &&
                    !ctx.title.empty()) {
                    if (auto cached = scClient_.getCachedPlaylist(ctx.id, ctx.urn)) {
                        scClient_.recordMixPlay(*cached);
                    } else if (!mixMeta.urn.empty() || mixMeta.id > 0) {
                        scClient_.recordMixPlay(mixMeta);
                    }
                    handleRecentMixes();
                }
                const bool isWaveCtx = (ctx.kind == "wave");
                if (isWaveCtx) {
                    std::scoped_lock waveLock(waveMutex_);
                    for (const auto& t : tracks) {
                        waveSeenIds_.insert(t.id);
                    }
                }
                {
                    std::scoped_lock lock(activeTrackMutex_);
                    activeContext_ = std::move(ctx);
                    pendingRestoreTrackId_ = 0;
                    pendingRestorePosSec_ = 0.0;
                }
                queue_.setQueue(std::move(tracks), startIdx);
                emitQueueState();
                playCurrentInQueue();
                if (isWaveCtx) {
                    postTask([this]() { maybeRefillWaveQueue(); });
                }
            });
        }
    } else if (action == "togglePlayPause") {
        const auto p = audio_.progress();
        if (p.state == audio::PlaybackState::Playing || p.state == audio::PlaybackState::Buffering) {
            audio_.pause();
            persistPlaybackState();
        } else {
            postTask([this]() {
                if (shuttingDown_.load()) return;
                if (audio_.progress().state == audio::PlaybackState::Paused) {
                    audio_.resume();
                } else {
                    playCurrentInQueue();
                }
            });
        }
    } else if (action == "nextTrack") {
        consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
        postTask([this]() {
            if (auto next = queue_.next(true)) {
                {
                    std::scoped_lock lock(activeTrackMutex_);
                    pendingRestoreTrackId_ = 0;
                    pendingRestorePosSec_ = 0.0;
                }
                playTrackObject(*next);
                emitQueueState();
                postTask([this]() { maybeRefillWaveQueue(); });
            }
        });
    } else if (action == "prevTrack") {
        const auto p = audio_.progress();
        if (p.positionSec > 4.0) {
            audio_.seek(0.0);
        } else {
            consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
            postTask([this]() {
                if (auto prev = queue_.previous()) {
                    {
                        std::scoped_lock lock(activeTrackMutex_);
                        pendingRestoreTrackId_ = 0;
                        pendingRestorePosSec_ = 0.0;
                    }
                    playTrackObject(*prev);
                    emitQueueState();
                }
            });
        }
    } else if (action == "seek") {
        const double sec = payload.value("seconds", 0.0);
        const auto p = audio_.progress();
        if (p.state == audio::PlaybackState::Idle) {
            std::optional<core::Track> active;
            {
                std::scoped_lock lock(activeTrackMutex_);
                if (activeTrack_) {
                    pendingRestoreTrackId_ = activeTrack_->id;
                    pendingRestorePosSec_ = std::max(0.0, sec);
                    active = activeTrack_;
                }
            }
            if (active) {
                emit("playbackProgress", {
                    {"state", "paused"},
                    {"positionSec", std::max(0.0, sec)},
                    {"durationSec", static_cast<double>(active->durationMs) / 1000.0},
                    {"bufferedSec", 0.0},
                    {"errorMessage", ""},
                });
                persistPlaybackState();
            }
        } else {
            audio_.seek(sec);
            // Force Discord timestamp re-sync on next progress tick
            std::scoped_lock lock(activeTrackMutex_);
            lastExtState_ = audio::PlaybackState::Buffering;
        }
    } else if (action == "setVolume") {
        const float vol = std::clamp(payload.value("volume", 0.85f), 0.0f, 1.0f);
        audio_.setVolume(vol);
        std::scoped_lock lock(settingsMutex_);
        settings_.volume = vol;
        settingsStore_.save(settings_);
    } else if (action == "setMuted") {
        const bool muted = payload.value("muted", false);
        audio_.setMuted(muted);
        std::scoped_lock lock(settingsMutex_);
        settings_.muted = muted;
        settingsStore_.save(settings_);
    } else if (action == "setAudioDsp") {
        handleSetAudioDsp(payload);
    } else if (action == "toggleShuffle") {
        queue_.setShuffle(!queue_.shuffle());
        emitQueueState();
        persistQueueState();
        postTask([this]() { persistPlaybackState(); });
    } else if (action == "cycleRepeat") {
        const auto cur = queue_.repeat();
        core::RepeatMode nextMode = core::RepeatMode::Off;
        if (cur == core::RepeatMode::Off) nextMode = core::RepeatMode::All;
        else if (cur == core::RepeatMode::All) nextMode = core::RepeatMode::One;
        queue_.setRepeat(nextMode);
        emitQueueState();
        persistQueueState();
        postTask([this]() { persistPlaybackState(); });
    } else if (action == "jumpQueue") {
        const size_t idx = payload.value("index", size_t{0});
        postTask([this, idx]() {
            if (auto t = queue_.jumpTo(idx)) {
                {
                    std::scoped_lock lock(activeTrackMutex_);
                    pendingRestoreTrackId_ = 0;
                    pendingRestorePosSec_ = 0.0;
                }
                playTrackObject(*t);
                emitQueueState();
                persistQueueState();
                postTask([this]() { maybeRefillWaveQueue(); });
            }
        });
    } else if (action == "removeQueue") {
        const size_t idx = payload.value("index", size_t{0});
        queue_.removeAt(idx);
        emitQueueState();
        persistQueueState();
        postTask([this]() { persistPlaybackState(); });
    } else if (action == "reorderQueue") {
        const size_t fromIdx = payload.value("fromIndex", size_t{0});
        const size_t toIdx = payload.value("toIndex", size_t{0});
        if (queue_.moveItem(fromIdx, toIdx)) {
            emitQueueState();
            persistQueueState();
            postTask([this]() { persistPlaybackState(); });
        }
    } else if (action == "clearQueue") {
        audio_.stop();
        queue_.clear();
        {
            std::scoped_lock lock(activeTrackMutex_);
            activeTrack_.reset();
            activeContext_ = PlaybackContext{};
            lastExtState_ = audio::PlaybackState::Idle;
            lastExtTrackId_ = 0;
            pendingRestoreTrackId_ = 0;
            pendingRestorePosSec_ = 0.0;
            pushDiscordPresenceLocked(std::nullopt, audio::PlaybackState::Idle, 0.0, 0.0);
        }
        sessionStore_.clearPlaybackState();
        SmtcStateFn stFn;
        {
            std::scoped_lock lock(cbMutex_);
            stFn = smtcState_;
        }
        if (stFn) stFn(false, false, 0.0, 0.0);
        emitQueueState();
        persistQueueState();
        emit("nowPlaying", {{"track", nullptr}, {"context", nullptr}});
    } else if (action == "enqueueNext") {
        const int64_t id = payload.value("id", int64_t{0});
        if (id > 0) {
            postTask([this, id, payload]() {
                core::Track t;
                if (auto cached = scClient_.getCachedTrack(id)) {
                    t = *cached;
                } else {
                    t.id = id;
                    t.title = payload.value("title", "");
                    t.artistName = payload.value("artistName", "");
                    t.artistId = payload.value("artistId", int64_t{0});
                    t.artworkUrl = payload.value("artworkUrl", "");
                    t.waveformUrl = payload.value("waveformUrl", "");
                    t.permalinkUrl = payload.value("permalinkUrl", "");
                    t.durationMs = payload.value("durationMs", int64_t{0});
                    t.liked = payload.value("liked", false);
                }
                queue_.enqueueNext(t);
                emitQueueState();
                persistQueueState();
                emitToast("info", settings().language == "ru" ? "Добавлено следующим в очередь" : "Added to play next");
            });
        }
    } else if (action == "toggleLike") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const bool like = payload.value("like", true);
        if (trackId > 0) {
            postTask([this, trackId, like]() { handleToggleLike(trackId, like); });
        }
    } else if (action == "toggleFollowArtist") {
        const int64_t artistId = payload.value("userId", payload.value("artistId", int64_t{0}));
        const bool follow = payload.value("follow", true);
        if (artistId > 0) {
            postTask([this, artistId, follow]() { handleToggleFollow(artistId, follow); });
        }
    } else if (action == "toggleFollow") {
        const int64_t artistId = payload.value("artistId", payload.value("userId", int64_t{0}));
        const bool follow = payload.value("follow", true);
        if (artistId > 0) {
            postTask([this, artistId, follow]() { handleToggleFollow(artistId, follow); });
        }
    } else if (action == "toggleRepost") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const bool repost = payload.value("repost", true);
        if (trackId > 0) {
            postTask([this, trackId, repost]() { handleToggleRepost(trackId, repost); });
        }
    } else if (action == "dislikeTrack") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const bool disliked = payload.value("disliked", true);
        if (trackId > 0) {
            postTask([this, trackId, disliked]() { handleDislikeTrack(trackId, disliked); });
        }
    } else if (action == "clearDisliked") {
        postTask([this]() { handleClearDisliked(); });
    } else if (action == "postComment") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const std::string body = payload.value("body", "");
        const int64_t timestampMs = payload.value("timestampMs", int64_t{-1});
        if (trackId > 0 && !body.empty()) {
            postTask([this, trackId, body, timestampMs]() { handlePostComment(trackId, body, timestampMs); });
        }
    } else if (action == "deleteComment") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const int64_t commentId = payload.value("commentId", int64_t{0});
        if (trackId > 0 && commentId > 0) {
            postTask([this, trackId, commentId]() { handleDeleteComment(trackId, commentId); });
        }
    } else if (action == "createPlaylist") {
        const std::string title = payload.value("title", "");
        const bool isPublic = payload.value("isPublic", true);
        const int64_t initialTrackId = payload.value("trackId", int64_t{0});
        if (!title.empty()) {
            postTask([this, title, isPublic, initialTrackId]() { handleCreatePlaylist(title, isPublic, initialTrackId); });
        }
    } else if (action == "addTrackToPlaylist") {
        const int64_t playlistId = payload.value("playlistId", int64_t{0});
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (playlistId > 0 && trackId > 0) {
            postTask([this, playlistId, trackId]() { handleModifyPlaylistTrack(playlistId, trackId, true); });
        }
    } else if (action == "removeTrackFromPlaylist") {
        const int64_t playlistId = payload.value("playlistId", int64_t{0});
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (playlistId > 0 && trackId > 0) {
            postTask([this, playlistId, trackId]() { handleModifyPlaylistTrack(playlistId, trackId, false); });
        }
    } else if (action == "deletePlaylist") {
        const int64_t playlistId = payload.value("playlistId", int64_t{0});
        if (playlistId > 0) {
            postTask([this, playlistId]() { handleDeletePlaylist(playlistId); });
        }
    } else if (action == "saveOffline") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (trackId > 0) {
            postTask([this, trackId]() { handleSaveOffline(trackId); });
        }
    } else if (action == "removeOffline") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (trackId > 0) {
            postTask([this, trackId]() { handleRemoveOffline(trackId); });
        }
    } else if (action == "loadOffline") {
        postTask([this]() { handleLoadOffline(); });
    } else if (action == "exportTrack") {
        const int64_t trackId = payload.value("trackId", int64_t{0});
        if (trackId > 0) {
            postTask([this, trackId]() { handleExportTrack(trackId); });
        }
    } else if (action == "loadStats") {
        postTask([this]() { handleLoadStats(); });
    } else if (action == "clearStats") {
        postTask([this]() { handleClearStats(); });
    } else if (action == "resolveUrl") {
        const std::string url = payload.value("url", "");
        if (!url.empty()) {
            postTask([this, url]() { handleResolveUrl(url); });
        }
    } else if (action == "updateSettings") {
        handleUpdateSettings(payload);
    } else if (action == "clearCache") {
        postTask([this]() {
            cache_.clear();
            emit("cacheStats", {{"bytes", cache_.totalBytes()}});
            emitToast("info", settings().language == "ru" ? "Кэш очищен" : "Cache cleared");
        });
    } else if (action == "openExternal") {
        const std::string url = payload.value("url", "");
        if (!url.empty()) {
            OpenExternalFn fn;
            {
                std::scoped_lock lock(cbMutex_);
                fn = openExternal_;
            }
            if (fn) fn(url);
        }
    } else if (action == "copyText") {
        const std::string text = payload.value("text", "");
        if (!text.empty()) {
            CopyTextFn fn;
            {
                std::scoped_lock lock(cbMutex_);
                fn = copyText_;
            }
            if (fn) fn(text);
            if (payload.value("notify", true)) {
                emitToast("info", settings().language == "ru" ? "Ссылка скопирована" : "Link copied");
            }
        }
#ifdef SOUNDLINE_ENABLE_DJ_MIX
    } else if (action == "djSetMode") {
        const bool enabled = payload.value("enabled", true);
        audio_.setDjMode(enabled);
    } else if (action == "djLoadDeck") {
        const int deckIdx = payload.value("deck", 0);
        const bool autoPlay = payload.value("autoPlay", false);
        const int64_t trackId = payload.value("trackId", int64_t{0});
        const nlohmann::json trackJson = payload.value("track", nlohmann::json::object());
        if (deckIdx == 0 || deckIdx == 1) {
            handleDjLoadDeck(deckIdx, trackJson, trackId, autoPlay);
        }
    } else if (action == "djDeckTransport") {
        const int deckIdx = payload.value("deck", 0);
        const std::string cmd = payload.value("cmd", "");
        if (deckIdx == 0 || deckIdx == 1) {
            if (cmd == "play") {
                audio_.djSetDeckPlaying(deckIdx, true);
            } else if (cmd == "pause") {
                audio_.djSetDeckPlaying(deckIdx, false);
            } else if (cmd == "toggle") {
                const auto dp = audio_.djProgress();
                const auto& d = (deckIdx == 0) ? dp.deckA : dp.deckB;
                audio_.djSetDeckPlaying(deckIdx, !d.playing);
            } else if (cmd == "seek") {
                audio_.djSeekDeck(deckIdx, payload.value("positionSec", 0.0));
            } else if (cmd == "setCue") {
                const auto dp = audio_.djProgress();
                const auto& d = (deckIdx == 0) ? dp.deckA : dp.deckB;
                const double sec = payload.contains("cueSec") ? payload.value("cueSec", 0.0) : d.positionSec;
                audio_.djSetDeckCue(deckIdx, sec);
            } else if (cmd == "jumpCue") {
                audio_.djJumpCue(deckIdx, payload.value("play", false));
            } else if (cmd == "stop") {
                audio_.djStopDeck(deckIdx);
            }
        }
    } else if (action == "djDeckTempo") {
        const int deckIdx = payload.value("deck", 0);
        if (deckIdx == 0 || deckIdx == 1) {
            if (payload.contains("nudge")) {
                audio_.djSetDeckNudge(deckIdx, static_cast<float>(payload.value("nudge", 1.0)));
            }
            if (payload.contains("tempoRatio") || payload.contains("preservePitch")) {
                const auto dp = audio_.djProgress();
                const auto& cur = (deckIdx == 0) ? dp.deckA : dp.deckB;
                const float ratio = static_cast<float>(payload.value("tempoRatio", static_cast<double>(cur.tempoRatio)));
                const bool keep = payload.value("preservePitch", cur.preservePitch);
                audio_.djSetDeckTempo(deckIdx, ratio, keep);
            }
        }
    } else if (action == "djDeckMixer") {
        const int deckIdx = payload.value("deck", 0);
        if (deckIdx == 0 || deckIdx == 1) {
            const float fader = static_cast<float>(payload.value("fader", 1.0));
            const float trim = static_cast<float>(payload.value("trim", 1.0));
            const float lowDb = static_cast<float>(payload.value("lowDb", 0.0));
            const float midDb = static_cast<float>(payload.value("midDb", 0.0));
            const float highDb = static_cast<float>(payload.value("highDb", 0.0));
            const float filterNorm = static_cast<float>(payload.value("filterNorm", 0.0));
            audio_.djSetDeckMixer(deckIdx, fader, trim, lowDb, midDb, highDb, filterNorm);
        }
    } else if (action == "djSetCrossfader") {
        const float cf = static_cast<float>(payload.value("crossfader", 0.5));
        const bool sharp = payload.value("sharpCut", false);
        audio_.djSetCrossfader(cf, sharp);
#endif
    } else if (action == "loadLyrics") {
        handleLoadLyrics(payload);
    } else if (action == "nudgeLyrics") {
        handleNudgeLyrics(payload.value("seconds", 0.0));
    } else if (action == "retryLyrics") {
        handleRetryLyrics();
    } else if (action == "setLyricsFollow") {
        handleSetLyricsFollow(payload.value("follow", true));
    } else if (action == "winMinimize" || action == "winToggleMaximize" ||
               action == "winClose" || action == "winStartDrag" ||
               action == "winResizeTop" || action == "toggleMiniMode" ||
               action == "exitApp") {
        WindowCmdFn fn;
        {
            std::scoped_lock lock(cbMutex_);
            fn = windowCmd_;
        }
        if (fn) fn(action);
    }
}

nlohmann::json AppController::composeLyricsPayloadLocked(const LyricsRequest& req, const std::string& key) const {
    nlohmann::json p = lyricsBase_.is_object() ? lyricsBase_ : nlohmann::json{{"state", "idle"}};
    p["trackId"] = req.trackId;
    p["title"] = req.title;
    p["artist"] = req.artist;
    if (p.value("state", "") == "synced") {
        auto it = lyricsOffsets_.find(key);
        p["offset"] = it != lyricsOffsets_.end() ? it->second : 0.0;
    }
    return p;
}

void AppController::handleLoadLyrics(const nlohmann::json& payload) {
    LyricsRequest req;
    req.trackId = payload.value("trackId", int64_t{0});
    req.title = payload.value("title", "");
    req.artist = payload.value("artist", "");
    req.url = payload.value("url", "");
    req.durationSec = payload.value("durationSec", 0.0);
    if (req.title.empty() || req.artist.empty()) {
        std::scoped_lock lock(activeTrackMutex_);
        if (!activeTrack_) return;
        if (req.title.empty()) req.title = activeTrack_->title;
        if (req.artist.empty()) req.artist = activeTrack_->artistName;
        if (req.url.empty()) req.url = activeTrack_->permalinkUrl;
        if (req.trackId == 0) req.trackId = activeTrack_->id;
        if (!(req.durationSec > 0.0)) req.durationSec = static_cast<double>(activeTrack_->durationMs) / 1000.0;
    }
    if (req.title.empty()) return;
    const std::string key = !req.url.empty() ? req.url : (req.artist + "\n" + req.title);

    nlohmann::json outPayload;
    uint64_t ticket = 0;
    bool needFetch = false;
    {
        std::scoped_lock lock(lyricsMutex_);
        lyricsRequest_ = req;
        lyricsKey_ = key;
        ticket = ++lyricsGeneration_;
        auto it = lyricsCache_.find(key);
        if (it != lyricsCache_.end()) {
            lyricsBase_ = it->second;
        } else {
            lyricsBase_ = nlohmann::json{{"state", "loading"}};
            needFetch = true;
        }
        outPayload = composeLyricsPayloadLocked(req, key);
    }
    emit("lyricsUpdated", outPayload);
    if (needFetch) {
        postTask([this, req, key, ticket]() { fetchLyrics(req, key, ticket); });
    }
}

void AppController::handleNudgeLyrics(double seconds) {
    if (!std::isfinite(seconds)) return;
    nlohmann::json outPayload;
    bool ok = false;
    {
        std::scoped_lock lock(lyricsMutex_);
        if (!lyricsRequest_ || !lyricsBase_.is_object() || lyricsBase_.value("state", "") != "synced" ||
            lyricsKey_.empty()) {
            return;
        }
        const double cur = lyricsOffsets_.count(lyricsKey_) ? lyricsOffsets_[lyricsKey_] : 0.0;
        double next = std::clamp(cur + seconds, -30.0, 30.0);
        next = std::round(next * 10.0) / 10.0;
        lyricsOffsets_[lyricsKey_] = next;
        outPayload = composeLyricsPayloadLocked(*lyricsRequest_, lyricsKey_);
        ok = true;
    }
    if (ok) emit("lyricsUpdated", outPayload);
}

void AppController::handleRetryLyrics() {
    LyricsRequest req;
    std::string key;
    nlohmann::json outPayload;
    uint64_t ticket = 0;
    {
        std::scoped_lock lock(lyricsMutex_);
        if (!lyricsRequest_) return;
        req = *lyricsRequest_;
        key = lyricsKey_;
        if (key.empty()) return;
        lyricsCache_.erase(key);
        lyricsBase_ = nlohmann::json{{"state", "loading"}};
        ticket = ++lyricsGeneration_;
        outPayload = composeLyricsPayloadLocked(req, key);
    }
    emit("lyricsUpdated", outPayload);
    postTask([this, req, key, ticket]() { fetchLyrics(req, key, ticket); });
}

void AppController::handleSetLyricsFollow(bool follow) {
    std::scoped_lock lock(lyricsMutex_);
    lyricsFollow_ = follow;
}

void AppController::fetchLyrics(LyricsRequest req, std::string key, uint64_t ticket) {
    const std::string userAgent = "aswain/" + normalizeAppVersion(ASWAIN_VERSION) + " (https://github.com/0kVoid/aswain)";
    nlohmann::json base;
    try {
        soundcloud::HttpClient http;
        auto fetch = [&http, &userAgent](const std::string& url, int& status, std::string& body) -> bool {
            const auto res = http.get(url, {{"User-Agent", userAgent}, {"Accept", "application/json"}});
            if (!res.error.empty() || res.statusCode <= 0) return false;
            status = res.statusCode;
            body = res.body;
            return true;
        };
        const auto look = lyrics::lookUpLyrics(req.title, req.artist, req.durationSec, fetch);
        if (!look.record) {
            const std::string sa = look.hasSearched ? look.searched.artist : req.artist;
            const std::string st = look.hasSearched ? look.searched.track : req.title;
            base = nlohmann::json{{"state", "none"}, {"searched", {{"artist", sa}, {"track", st}}}};
        } else {
            base = lyrics::buildState(*look.record, look.synced);
            if (base.value("state", "") == "none") {
                base["searched"] = {{"artist", req.artist}, {"track", req.title}};
            }
        }
    } catch (...) {
        base = nlohmann::json{{"state", "error"}};
    }
    if (shuttingDown_.load()) return;

    nlohmann::json outPayload;
    bool emitNow = false;
    {
        std::scoped_lock lock(lyricsMutex_);
        if (base.value("state", "") != "error") {
            auto [it, inserted] = lyricsCache_.insert_or_assign(key, base);
            (void)it;
            if (inserted) lyricsCacheOrder_.push_back(key);
            while (lyricsCacheOrder_.size() > 200) {
                const std::string old = lyricsCacheOrder_.front();
                lyricsCacheOrder_.pop_front();
                lyricsCache_.erase(old);
            }
        }
        if (ticket == lyricsGeneration_ && key == lyricsKey_ && lyricsRequest_) {
            lyricsBase_ = base;
            outPayload = composeLyricsPayloadLocked(*lyricsRequest_, key);
            emitNow = true;
        }
    }
    if (emitNow) emit("lyricsUpdated", outPayload);
}

void AppController::onAuthSuccess(const std::string& oauthToken, const std::string& clientId, const std::string& refreshToken) {
    emit("authModalState", {{"open", false}});
    if (oauthToken.empty()) {
        return;
    }
    scClient_.setSession(oauthToken, clientId, refreshToken);
    authRetryPending_.store(false);
    authRetryAttempt_.store(0);
    postTask([this]() {
        (void)scClient_.ensureClientId(false);
        std::string err;
        auto me = scClient_.fetchMe(&err);
        if (me) {
            authRetryPending_.store(false);
            authRetryAttempt_.store(0);
            {
                std::scoped_lock lock(userMutex_);
                currentUser_ = me;
            }
            syncCurrentAccountToStore(*me);
            emitAuthState();
            emitToast("info", settings().language == "ru" ? "Аккаунт SoundCloud подключён" : "Signed in to SoundCloud");

            postTask([this]() {
                scClient_.refreshLikedIds();
                scClient_.refreshFollowedIds();
                scClient_.refreshRepostedIds();
                emit("likedIdsSynced", {{"ids", scClient_.likedTrackIdsSnapshot()}});
                handleDiscover(true);
            });
        } else {
            if (err == "Session expired") {
                authRetryPending_.store(false);
                authRetryAttempt_.store(0);
                scClient_.clearSession();
                {
                    std::scoped_lock lock(userMutex_);
                    currentUser_.reset();
                }
                emitAuthState();
            } else {
                authRetryAttempt_.store(0);
                scheduleAuthRetry();
            }
            emitToast("error", err.empty() ? "Failed to verify SoundCloud session" : err);
        }
    });
}

void AppController::onAuthCancelled() {
    emit("authModalState", {{"open", false}});
}

void AppController::onProfileAuthCookies(const std::string& oauthToken, const std::string& refreshToken) {
    profileCookiesChecked_.store(true);
    bool adopted = false;
    if (!refreshToken.empty()) {
        adopted = scClient_.adoptRefreshToken(oauthToken, refreshToken);
        if (adopted) {
            emitAccountsState();
        }
    }
    if (bootstrapDone_.load() && scClient_.hasAuthToken() && !authVerifyBusy_.exchange(true)) {
        postTask([this]() { verifySavedSession(); });
    }
}

void AppController::onMediaAction(platform::MediaAction action) {
    switch (action) {
        case platform::MediaAction::PlayPause: {
            const auto p = audio_.progress();
            if (p.state == audio::PlaybackState::Playing || p.state == audio::PlaybackState::Buffering) {
                audio_.pause();
            } else if (p.state == audio::PlaybackState::Paused) {
                audio_.resume();
            } else {
                postTask([this]() { playCurrentInQueue(); });
            }
            break;
        }
        case platform::MediaAction::Next:
            consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
            postTask([this]() {
                if (auto next = queue_.next(true)) {
                    {
                        std::scoped_lock lock(activeTrackMutex_);
                        pendingRestoreTrackId_ = 0;
                        pendingRestorePosSec_ = 0.0;
                    }
                    playTrackObject(*next);
                    emitQueueState();
                    postTask([this]() { maybeRefillWaveQueue(); });
                }
            });
            break;
        case platform::MediaAction::Previous:
            postTask([this]() {
                if (auto prev = queue_.previous()) {
                    playTrackObject(*prev);
                    emitQueueState();
                }
            });
            break;
        case platform::MediaAction::Stop:
            audio_.stop();
            {
                std::scoped_lock lock(activeTrackMutex_);
                activeTrack_.reset();
                lastExtState_ = audio::PlaybackState::Idle;
                pushDiscordPresenceLocked(std::nullopt, audio::PlaybackState::Idle, 0.0, 0.0);
            }
            break;
        case platform::MediaAction::LikeCurrent:
            postTask([this]() {
                std::optional<core::Track> tr;
                {
                    std::scoped_lock lock(activeTrackMutex_);
                    tr = activeTrack_;
                }
                if (tr && tr->id > 0) {
                    handleToggleLike(tr->id, !tr->liked);
                }
            });
            break;
        case platform::MediaAction::ToggleMiniPlayer: {
            WindowCmdFn fn;
            {
                std::scoped_lock lock(cbMutex_);
                fn = windowCmd_;
            }
            if (fn) fn("toggleMiniMode");
            break;
        }
    }
}

void AppController::onNavAction(std::string_view direction) {
    emit("navAction", {{"dir", direction}});
}

void AppController::onWindowMaximizedChanged(bool maximized) {
    emit("windowState", {{"maximized", maximized}});
}

void AppController::onWindowVisibilityChanged(bool visible) {
    const bool prev = uiWindowVisible_.exchange(visible, std::memory_order_relaxed);
    if (!prev && visible) {
        const auto p = audio_.progress();
        if (p.state != audio::PlaybackState::Idle) {
            emit("playbackProgress", {
                {"state", playbackStateToString(p.state)},
                {"positionSec", p.positionSec},
                {"durationSec", p.durationSec},
                {"bufferedSec", p.bufferedSec},
                {"errorMessage", p.errorMessage},
            });
        }
    }
}

void AppController::onMiniModeChanged(bool miniMode) {
    emit("miniModeUpdated", {{"miniMode", miniMode}});
}

void AppController::checkForUpdates(bool manual) {
    const std::string current = normalizeAppVersion(ASWAIN_VERSION);
    std::string latest;
    std::string url = "https://github.com/0kVoid/aswain/releases/tag/aswain";
    std::string downloadUrl;
    int64_t downloadSize = 0;
    std::string err;
    try {
        soundcloud::HttpClient http;
        const auto res = http.get(
            "https://api.github.com/repos/0kVoid/aswain/releases/tags/aswain",
            {
                {"User-Agent", "aswain/" + current + " (https://github.com/0kVoid/aswain)"},
                {"Accept", "application/vnd.github+json"},
            });
        if (!res.error.empty()) {
            err = res.error;
        } else if (res.statusCode < 200 || res.statusCode >= 300) {
            err = "HTTP " + std::to_string(res.statusCode);
        } else {
            const auto body = nlohmann::json::parse(res.body, nullptr, false);
            if (body.is_discarded() || !body.is_object()) {
                err = "bad response";
            } else {
                latest = normalizeAppVersion(body.value("name", std::string{}));
                const std::string html = body.value("html_url", std::string{});
                if (!html.empty()) {
                    url = html;
                }
                std::string fallbackUrl;
                int64_t fallbackSize = 0;
                if (body.contains("assets") && body["assets"].is_array()) {
                    for (const auto& asset : body["assets"]) {
                        if (!asset.is_object()) continue;
                        const std::string name = asset.value("name", std::string{});
                        const std::string assetUrl = asset.value("browser_download_url", std::string{});
                        const int64_t assetSize = asset.value("size", static_cast<int64_t>(0));
                        if (assetUrl.empty()) continue;
                        if (name == "AswainSetup.exe") {
                            downloadUrl = assetUrl;
                            downloadSize = assetSize;
                            break;
                        }
                        if (name == "Aswain.exe" && fallbackUrl.empty()) {
                            fallbackUrl = assetUrl;
                            fallbackSize = assetSize;
                        }
                    }
                }
                if (downloadUrl.empty() && !fallbackUrl.empty()) {
                    downloadUrl = fallbackUrl;
                    downloadSize = fallbackSize;
                }
            }
        }
    } catch (const std::exception& e) {
        err = e.what();
    } catch (...) {
        err = "network error";
    }
    if (shuttingDown_.load()) {
        return;
    }
    {
        std::scoped_lock lock(updateMutex_);
        updateDownloadUrl_ = downloadUrl;
        updateDownloadVersion_ = latest;
        updateDownloadSize_.store(downloadSize);
    }
    const bool available = err.empty() && !latest.empty() && compareAppVersions(latest, current) > 0;
    emit("updateCheckResult", {
        {"status", !err.empty() ? "error" : (available ? "available" : "current")},
        {"currentVersion", current},
        {"latestVersion", latest},
        {"url", url},
        {"downloadUrl", downloadUrl},
        {"downloadSize", downloadSize},
        {"error", err},
        {"manual", manual},
    });
    if (available) {
        emit("updateAvailable", {
            {"version", latest},
            {"url", url},
            {"downloadUrl", downloadUrl},
            {"downloadSize", downloadSize},
        });
    }
}

void AppController::downloadUpdate() {
    if (shuttingDown_.load()) {
        return;
    }
    if (updateDownloading_.exchange(true)) {
        return;
    }
    struct ResetGuard {
        std::atomic<bool>& flag;
        ~ResetGuard() { flag.store(false); }
    } reset{updateDownloading_};

    std::string url;
    std::string version;
    {
        std::scoped_lock lock(updateMutex_);
        url = updateDownloadUrl_;
        version = updateDownloadVersion_;
    }
    emit("updateDownloadState", {
        {"status", "downloading"},
        {"progress", 0},
        {"version", version},
    });
    if (url.empty()) {
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 0},
            {"version", version},
            {"error", "download url missing"},
        });
        return;
    }

    std::error_code ec;
    const auto dir = updateTempDir();
    std::filesystem::remove_all(dir, ec);
    ec.clear();
    std::filesystem::create_directories(dir, ec);
    if (ec) {
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 0},
            {"version", version},
            {"error", "cannot create temp dir"},
        });
        return;
    }
    const auto targetPath = dir / L"AswainSetup.exe";
    const auto partPath = dir / L"AswainSetup.exe.part";
    std::ofstream out(partPath, std::ios::binary | std::ios::trunc);
    if (!out) {
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 0},
            {"version", version},
            {"error", "cannot open temp file"},
        });
        return;
    }

    int64_t received = 0;
    int lastPercent = -1;
    int64_t lastEmitMs = 0;
    std::string writeError;
    const int64_t expectedTotal = updateDownloadSize_.load();
    auto nowMs = []() {
        return std::chrono::duration_cast<std::chrono::milliseconds>(
                   std::chrono::steady_clock::now().time_since_epoch())
            .count();
    };

    soundcloud::HttpClient http;
    std::string streamErr;
    const int statusCode = http.streamBinary(
        url,
        {{"User-Agent", "aswain/" + normalizeAppVersion(ASWAIN_VERSION) + " (https://github.com/0kVoid/aswain)"}},
        [&](const uint8_t* data, size_t len, int64_t contentLength) -> bool {
            if (shuttingDown_.load()) {
                writeError = "cancelled";
                return false;
            }
            out.write(reinterpret_cast<const char*>(data), static_cast<std::streamsize>(len));
            if (!out) {
                writeError = "write failed";
                return false;
            }
            received += static_cast<int64_t>(len);
            const int64_t total = contentLength > 0 ? contentLength : expectedTotal;
            int percent = 0;
            if (total > 0) {
                percent = static_cast<int>((received * 100) / total);
                if (percent < 0) percent = 0;
                if (percent > 100) percent = 100;
            }
            if (percent == 100 && lastPercent != 100 && contentLength <= 0 && total <= 0) {
                percent = 99;
            }
            const int64_t now = nowMs();
            if (percent != lastPercent && (percent == 100 || now - lastEmitMs >= 160 || lastPercent < 0)) {
                lastPercent = percent;
                lastEmitMs = now;
                emit("updateDownloadState", {
                    {"status", "downloading"},
                    {"progress", percent},
                    {"received", received},
                    {"total", total > 0 ? total : 0},
                    {"version", version},
                });
            }
            return true;
        },
        &streamCancelFlag_,
        &streamErr);

    out.flush();
    const bool writeOk = static_cast<bool>(out);
    out.close();

    if (!writeError.empty() || !streamErr.empty() || statusCode < 200 || statusCode >= 300 || !writeOk || received <= 0) {
        std::filesystem::remove(partPath, ec);
        std::string message = !writeError.empty() ? writeError : (!streamErr.empty() ? streamErr : ("HTTP " + std::to_string(statusCode)));
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 0},
            {"version", version},
            {"error", message},
        });
        return;
    }

    std::filesystem::remove(targetPath, ec);
    ec.clear();
    std::filesystem::rename(partPath, targetPath, ec);
    if (ec) {
        std::filesystem::remove(partPath, ec);
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 0},
            {"version", version},
            {"error", "cannot finalize download"},
        });
        return;
    }
    emit("updateDownloadState", {
        {"status", "ready"},
        {"progress", 100},
        {"version", version},
        {"size", received},
    });
}

void AppController::installUpdate() {
    std::error_code ec;
    const auto dir = updateTempDir();
    const auto installer = dir / L"AswainSetup.exe";
    if (!std::filesystem::exists(installer, ec)) {
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 0},
            {"error", "installer missing"},
        });
        return;
    }
    const std::wstring exePath = installer.wstring();
    const std::wstring tempDir = dir.wstring();
    const std::wstring cmd =
        L"\"" + exePath + L"\" /S /UPDATE /WAITPID=" + std::to_wstring(GetCurrentProcessId()) +
        L" /TEMP=\"" + tempDir + L"\"";
    std::vector<wchar_t> cmdBuf(cmd.begin(), cmd.end());
    cmdBuf.push_back(L'\0');
    STARTUPINFOW si{};
    si.cb = sizeof(si);
    PROCESS_INFORMATION pi{};
    const BOOL ok = CreateProcessW(
        exePath.c_str(),
        cmdBuf.data(),
        nullptr,
        nullptr,
        FALSE,
        0,
        nullptr,
        dir.wstring().c_str(),
        &si,
        &pi);
    if (!ok) {
        emit("updateDownloadState", {
            {"status", "error"},
            {"progress", 100},
            {"error", "cannot start installer"},
        });
        return;
    }
    CloseHandle(pi.hThread);
    CloseHandle(pi.hProcess);
    emit("updateDownloadState", {
        {"status", "installing"},
        {"progress", 100},
    });
    WindowCmdFn cmdFn;
    {
        std::scoped_lock lock(cbMutex_);
        cmdFn = windowCmd_;
    }
    if (cmdFn) {
        cmdFn("exitApp");
    }
}

void AppController::handleBootstrap() {
    restoreSavedAccountIdentity();
    if (queue_.snapshot().tracks.empty()) {
        const auto savedQ = sessionStore_.loadQueue();
        if (!savedQ.tracks.empty()) {
            queue_.setQueue(savedQ.tracks, savedQ.currentIndex);
            queue_.setShuffle(savedQ.shuffle);
            queue_.setRepeat(savedQ.repeat);
            {
                std::scoped_lock lock(activeTrackMutex_);
                activeContext_ = PlaybackContext{
                    savedQ.contextKind,
                    savedQ.contextId,
                    savedQ.contextUrn,
                    savedQ.contextTitle,
                    savedQ.contextPermalinkUrl,
                };
                if (auto cur = queue_.current()) {
                    activeTrack_ = *cur;
                    lastExtTrackId_ = cur->id;
                    lastExtState_ = audio::PlaybackState::Paused;
                }
            }
        }
    }

    const auto s = settings();
    nlohmann::json devArr = nlohmann::json::array();
    for (const auto& d : audio_.enumerateDevices()) {
        devArr.push_back({{"id", d.id}, {"name", d.name}, {"isDefault", d.isDefault}});
    }

    nlohmann::json currentUserJson = nullptr;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) {
            currentUserJson = core::userToJson(*currentUser_);
        }
    }
    emit("bootstrap", {
        {"user", std::move(currentUserJson)},
        {"appVersion", normalizeAppVersion(ASWAIN_VERSION)},
        {"settings", {
            {"volume", s.volume},
            {"muted", s.muted},
            {"boostPercent", s.boostPercent},
            {"eqPreset", s.eqPreset},
            {"eqBands", s.eqBandsDb},
            {"playbackSpeed", s.playbackSpeed},
            {"preservePitch", s.preservePitch},
            {"reverbPercent", s.reverbPercent},
            {"normalizeVolume", s.normalizeVolume},
            {"crossfadeSeconds", s.crossfadeSeconds},
            {"audioDeviceId", s.audioDeviceId},
            {"language", s.language},
            {"accentColor", s.accentColor},
            {"themeSurface", s.themeSurface},
            {"cacheMaxMb", s.cacheMaxMb},
            {"globalMediaKeys", s.globalMediaKeys},
            {"minimizeToTray", s.minimizeToTray},
            {"customHotkeysEnabled", s.customHotkeysEnabled},
            {"hkPlayPause", s.hkPlayPause},
            {"hkNext", s.hkNext},
            {"hkPrev", s.hkPrev},
            {"hkLike", s.hkLike},
            {"hkMiniMode", s.hkMiniMode},
            {"discordRpc", s.discordRpc},
            {"discordClientId", s.discordClientId},
            {"networkMode", s.networkMode},
            {"customProxy", s.customProxy},
        }},
        {"audioDevices", std::move(devArr)},
        {"cacheBytes", cache_.totalBytes()},
        {"dislikedIds", scClient_.dislikedTrackIdsSnapshot()},
        {"dislikedCount", scClient_.dislikedTracksCount()},
#ifdef SOUNDLINE_ENABLE_DJ_MIX
        {"djMixEnabled", true},
#else
        {"djMixEnabled", false},
#endif
    });

    emitNetworkStatus(bypassProxy_.status());
    {
        std::scoped_lock lock(activeTrackMutex_);
        pushDiscordPresenceLocked(activeTrack_, lastExtState_, 0.0, 0.0);
    }

    restorePlaybackState();
    handleLoadOffline();
    emitCustomMixesState();
    emitAccountsState();
    emitTasteProfileState(scClient_.currentTasteProfile());
    postTask([this]() { ensureBackgroundTasteSyncScheduled(); });
    postTask([this]() { (void)bypassProxy_.runConnectivityCheck(); });
    if (!updateCheckStarted_.exchange(true)) {
        postTask([this]() { checkForUpdates(false); });
    }
    handleDiscover(false);

    bootstrapDone_.store(true);
    // Older sessions stored only the access token. Wait briefly for the
    // profile-cookie reader to hand over any refresh token before verifying.
    const bool waitingForProfileCookies =
        scClient_.hasAuthToken() && scClient_.refreshToken().empty() && !profileCookiesChecked_.load();
    if (scClient_.hasAuthToken() && !waitingForProfileCookies && !authVerifyBusy_.exchange(true)) {
        verifySavedSession();
    }
    if (scClient_.isTasteRefreshDue(soundcloud::SoundCloudClient::kTasteRefreshIntervalSec)) {
        syncTasteAndEmit(true);
    } else if (scClient_.currentTasteProfile().artistNames.empty()) {
        syncTasteAndEmit(false);
    }
}

void AppController::emitAuthState() {
    nlohmann::json userJson = nullptr;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) {
            userJson = core::userToJson(*currentUser_);
        }
    }
    emit("authUpdated", {{"user", userJson}});
    emitAccountsState();
}

void AppController::emitAccountsState() {
    int64_t activeId = 0;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) activeId = currentUser_->id;
    }
    const auto accounts = sessionStore_.loadAccounts();
    nlohmann::json list = nlohmann::json::array();
    for (const auto& acc : accounts) {
        list.push_back({
            {"id", acc.userId},
            {"username", acc.username},
            {"avatarUrl", acc.avatarUrl},
            {"permalinkUrl", acc.permalinkUrl},
            {"lastUsedSec", acc.lastUsedSec},
            {"active", activeId > 0 && acc.userId == activeId},
        });
    }
    emit("accountsUpdated", {
        {"accounts", std::move(list)},
        {"activeUserId", activeId},
    });
}

void AppController::restoreSavedAccountIdentity() {
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) {
            return;
        }
    }
    const std::string token = scClient_.oauthToken();
    if (token.empty()) {
        return;
    }
    const auto accounts = sessionStore_.loadAccounts();
    for (const auto& acc : accounts) {
        if (acc.oauthToken != token) {
            continue;
        }
        core::User u;
        u.id = acc.userId;
        u.username = acc.username;
        u.avatarUrl = acc.avatarUrl;
        u.permalinkUrl = acc.permalinkUrl;
        std::scoped_lock lock(userMutex_);
        if (!currentUser_ && u.id > 0 && !u.username.empty()) {
            currentUser_ = std::move(u);
        }
        return;
    }
}

void AppController::scheduleAuthRetry() {
    const int attempt = authRetryAttempt_.fetch_add(1);
    int delaySec = 3;
    for (int i = 0; i < attempt && delaySec < 120; ++i) {
        delaySec *= 2;
    }
    if (delaySec > 120) {
        delaySec = 120;
    }
    const int64_t nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                              std::chrono::steady_clock::now().time_since_epoch())
                              .count();
    authRetryAtMs_.store(nowMs + static_cast<int64_t>(delaySec) * 1000);
    authRetryPending_.store(true);
}

void AppController::verifySavedSession() {
    if (shuttingDown_.load()) {
        authVerifyBusy_.store(false);
        return;
    }
    if (!scClient_.hasAuthToken()) {
        authVerifyBusy_.store(false);
        authRetryPending_.store(false);
        authRetryAttempt_.store(0);
        return;
    }
    const std::string tokenAtStart = scClient_.oauthToken();
    std::string err;
    auto me = scClient_.fetchMe(&err);
    if (scClient_.oauthToken() != tokenAtStart) {
        authVerifyBusy_.store(false);
        return;
    }
    if (!me) {
        if (err == "Session expired") {
            authRetryPending_.store(false);
            authRetryAttempt_.store(0);
            scClient_.clearSession();
            {
                std::scoped_lock lock(userMutex_);
                currentUser_.reset();
            }
            emitAuthState();
        } else {
            // Transient network / client_id resolution failure: keep the persisted
            // session and optimistic user, then retry with backoff.
            scheduleAuthRetry();
        }
        authVerifyBusy_.store(false);
        return;
    }
    authRetryPending_.store(false);
    authRetryAttempt_.store(0);
    {
        std::scoped_lock lock(userMutex_);
        currentUser_ = me;
    }
    syncCurrentAccountToStore(*me);
    emitAuthState();
    scClient_.refreshLikedIds();
    scClient_.refreshFollowedArtistIds();
    scClient_.refreshRepostedTrackIds();
    emit("likedIdsSynced", {{"ids", scClient_.likedTrackIdsSnapshot()}});
    emit("socialIdsSynced", {
        {"followedArtistIds", scClient_.followedArtistIdsSnapshot()},
        {"repostedTrackIds", scClient_.repostedTrackIdsSnapshot()},
    });
    {
        std::optional<core::Track> restored;
        {
            std::scoped_lock lock(activeTrackMutex_);
            if (activeTrack_) {
                activeTrack_->liked = scClient_.isTrackLikedLocal(activeTrack_->id);
                activeTrack_->reposted = scClient_.isTrackRepostedLocal(activeTrack_->id);
                restored = activeTrack_;
            }
        }
        if (restored) {
            emit("likeUpdated", {{"trackId", restored->id}, {"liked", restored->liked}, {"track", core::trackToJson(*restored)}});
            emit("repostUpdated", {{"trackId", restored->id}, {"reposted", restored->reposted}});
        }
    }
    handleDiscover(false);
    authVerifyBusy_.store(false);
}

void AppController::syncCurrentAccountToStore(const core::User& user) {
    if (user.id <= 0 || !scClient_.hasAuthToken()) {
        return;
    }
    soundcloud::SavedAccountData acc;
    acc.userId = user.id;
    acc.username = user.username;
    acc.avatarUrl = user.avatarUrl;
    acc.permalinkUrl = user.permalinkUrl;
    acc.oauthToken = scClient_.oauthToken();
    acc.clientId = scClient_.clientId();
    acc.refreshToken = scClient_.refreshToken();
    acc.lastUsedSec = std::chrono::duration_cast<std::chrono::seconds>(
        std::chrono::system_clock::now().time_since_epoch()).count();
    (void)sessionStore_.upsertAccount(acc);
    emitAccountsState();
}

void AppController::handleAuthRefreshed(const std::string& oauthToken, const std::string& refreshToken) {
    emitAccountsState();
    UpdateAuthCookiesFn fn;
    {
        std::scoped_lock lock(cbMutex_);
        fn = updateAuthCookies_;
    }
    if (fn) {
        fn(oauthToken, refreshToken);
    }
}

void AppController::handleAddAccount() {
    ClearCookiesFn clearFn;
    OpenAuthFn authFn;
    {
        std::scoped_lock lock(cbMutex_);
        clearFn = clearCookies_;
        authFn = openAuth_;
    }
    if (clearFn) {
        clearFn();
    }
    emit("authModalState", {{"open", true}});
    if (authFn) {
        authFn("https://soundcloud.com/signin");
    }
}

void AppController::handleSwitchAccount(int64_t userId) {
    if (userId <= 0) return;
    const auto accounts = sessionStore_.loadAccounts();
    std::optional<soundcloud::SavedAccountData> target;
    for (const auto& acc : accounts) {
        if (acc.userId == userId) {
            target = acc;
            break;
        }
    }
    const bool ru = (settings().language == "ru");
    if (!target || target->oauthToken.empty()) {
        emitToast("error", ru ? "Сохранённая сессия не найдена" : "Saved account session not found");
        return;
    }

    {
        std::scoped_lock lock(waveMutex_);
        waveSeenIds_.clear();
        waveRecentHistory_.clear();
    }

    scClient_.setSession(target->oauthToken, target->clientId, target->refreshToken);
    authRetryPending_.store(false);
    authRetryAttempt_.store(0);
    std::string err;
    auto me = scClient_.fetchMe(&err);
    if (me) {
        authRetryPending_.store(false);
        authRetryAttempt_.store(0);
        ClearCookiesFn clearFn;
        UpdateAuthCookiesFn updateFn;
        {
            std::scoped_lock lock(cbMutex_);
            clearFn = clearCookies_;
            updateFn = updateAuthCookies_;
        }
        if (clearFn) clearFn();
        if (updateFn) updateFn(scClient_.oauthToken(), scClient_.refreshToken());
        {
            std::scoped_lock lock(userMutex_);
            currentUser_ = me;
        }
        syncCurrentAccountToStore(*me);
        emitAuthState();
        postTask([this]() {
            scClient_.refreshLikedIds();
            scClient_.refreshFollowedArtistIds();
            scClient_.refreshRepostedTrackIds();
            emit("likedIdsSynced", {{"ids", scClient_.likedTrackIdsSnapshot()}});
            emit("socialIdsSynced", {
                {"followedArtistIds", scClient_.followedArtistIdsSnapshot()},
                {"repostedTrackIds", scClient_.repostedTrackIdsSnapshot()},
            });
            syncTasteAndEmit(true);
            handleDiscover(true);
        });
        emitToast("info", (ru ? "Переключено на " : "Switched to ") + me->username);
    } else {
        emitToast("error", err.empty() ? (ru ? "Сессия аккаунта истекла, войдите заново" : "Account session expired, please sign in again") : err);
        if (err != "Session expired") {
            authRetryAttempt_.store(0);
            scheduleAuthRetry();
        }
        emitAuthState();
    }
}

void AppController::handleRemoveAccount(int64_t userId) {
    if (userId <= 0) return;
    int64_t currentId = 0;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) currentId = currentUser_->id;
    }
    if (sessionStore_.removeAccount(userId)) {
        const bool ru = (settings().language == "ru");
        emitToast("info", ru ? "Аккаунт удалён из списка" : "Account removed from saved list");
        if (currentId == userId) {
            const auto remaining = sessionStore_.loadAccounts();
            if (!remaining.empty()) {
                handleSwitchAccount(remaining.front().userId);
                return;
            }
            authRetryPending_.store(false);
            authRetryAttempt_.store(0);
            scClient_.clearSession();
            {
                std::scoped_lock lock(userMutex_);
                currentUser_.reset();
            }
            ClearCookiesFn clearFn;
            {
                std::scoped_lock lock(cbMutex_);
                clearFn = clearCookies_;
            }
            if (clearFn) clearFn();
            emitAuthState();
            handleDiscover(true);
            return;
        }
        emitAccountsState();
    }
}

void AppController::handleDiscover(bool forceRefresh) {
    const auto data = scClient_.fetchDiscover(forceRefresh);
    nlohmann::json sections = nlohmann::json::array();
    for (const auto& sec : data.mixSections) {
        sections.push_back(core::mixSectionToJson(sec));
    }
    nlohmann::json charts = nlohmann::json::array();
    for (const auto& t : data.chartTracks) {
        charts.push_back(core::trackToJson(t));
    }
    emit("discoverLoaded", {
        {"sections", std::move(sections)},
        {"charts", std::move(charts)},
        {"error", data.error},
    });
    handleHistory();
    handleRecentMixes();
}

void AppController::handleStream(const std::string& nextHref, bool forceRefresh) {
    std::string err;
    const auto fc = scClient_.fetchStream(nextHref, &err, forceRefresh);
    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : fc.tracks) {
        tracks.push_back(core::trackToJson(t));
    }
    nlohmann::json playlists = nlohmann::json::array();
    for (const auto& p : fc.playlists) {
        playlists.push_back(core::playlistToJson(p, false));
    }
    emit("streamLoaded", {
        {"tracks", std::move(tracks)},
        {"playlists", std::move(playlists)},
        {"nextHref", fc.nextHref},
        {"append", !nextHref.empty()},
        {"error", err},
    });
}

void AppController::handleLoadWave(
    bool append,
    int64_t seedTrackId,
    bool forceRefresh,
    const std::vector<int64_t>& uiExcludeIds,
    const std::string& waveMode) {
    const std::string effWaveMode =
        (waveMode == "discovery" || waveMode == "current" || waveMode == "taste")
            ? waveMode
            : (!waveMode_.empty() ? waveMode_ : "taste");
    waveMode_ = effWaveMode;

    std::vector<int64_t> excludeIds;
    {
        std::scoped_lock lock(waveMutex_);
        if (!append) {
            for (int64_t id : uiExcludeIds) {
                if (id > 0 && std::find(waveRecentHistory_.begin(), waveRecentHistory_.end(), id) == waveRecentHistory_.end()) {
                    waveRecentHistory_.push_back(id);
                }
            }
            while (waveRecentHistory_.size() > 75) {
                waveRecentHistory_.pop_front();
            }
            excludeIds.assign(waveRecentHistory_.begin(), waveRecentHistory_.end());
            waveSeenIds_.clear();
            waveSeenIds_.insert(waveRecentHistory_.begin(), waveRecentHistory_.end());
        } else {
            excludeIds.assign(waveSeenIds_.begin(), waveSeenIds_.end());
        }
    }

    int64_t effectiveSeed = seedTrackId;
    if (effectiveSeed <= 0) {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeTrack_) effectiveSeed = activeTrack_->id;
    }

    auto batch = scClient_.fetchWaveBatch(excludeIds, effectiveSeed, nullptr, forceRefresh, effWaveMode);
    if (!append && batch.tracks.size() < 10 && excludeIds.size() > uiExcludeIds.size()) {
        // Pool exhausted under 75-track exclusion window -> relax to exclude only currently displayed tracks
        batch = scClient_.fetchWaveBatch(uiExcludeIds, effectiveSeed, nullptr, true, effWaveMode);
        std::scoped_lock lock(waveMutex_);
        waveRecentHistory_.clear();
    }
    {
        std::scoped_lock lock(waveMutex_);
        for (const auto& t : batch.tracks) {
            waveSeenIds_.insert(t.id);
            if (!append) {
                waveRecentHistory_.push_back(t.id);
                while (waveRecentHistory_.size() > 75) {
                    waveRecentHistory_.pop_front();
                }
            }
        }
    }

    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : batch.tracks) {
        tracks.push_back(core::trackToJson(t));
    }
    emit("waveLoaded", {
        {"tracks", std::move(tracks)},
        {"basis", batch.basis},
        {"waveMode", effWaveMode},
        {"tasteArtists", batch.tasteArtists},
        {"tasteGenres", batch.tasteGenres},
        {"append", append},
        {"error", batch.error},
    });
    emitTasteProfileState(scClient_.currentTasteProfile());
}

void AppController::handleStartWave(int64_t seedTrackId, const std::string& waveMode) {
    const std::string effWaveMode =
        (waveMode == "discovery" || waveMode == "current" || waveMode == "taste")
            ? waveMode
            : (!waveMode_.empty() ? waveMode_ : "taste");
    waveMode_ = effWaveMode;

    {
        std::scoped_lock lock(waveMutex_);
        waveSeenIds_.clear();
    }

    int64_t effectiveSeed = seedTrackId;
    if (effectiveSeed <= 0) {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeTrack_) effectiveSeed = activeTrack_->id;
    }

    const auto batch = scClient_.fetchWaveBatch({}, effectiveSeed, nullptr, true, effWaveMode);
    if (batch.tracks.empty()) {
        emit("waveLoaded", {
            {"tracks", nlohmann::json::array()},
            {"basis", batch.basis},
            {"waveMode", effWaveMode},
            {"tasteArtists", batch.tasteArtists},
            {"tasteGenres", batch.tasteGenres},
            {"append", false},
            {"error", batch.error},
        });
        return;
    }

    {
        std::scoped_lock lock(waveMutex_);
        for (const auto& t : batch.tracks) {
            waveSeenIds_.insert(t.id);
            waveRecentHistory_.push_back(t.id);
            while (waveRecentHistory_.size() > 75) {
                waveRecentHistory_.pop_front();
            }
        }
    }

    nlohmann::json tracksJson = nlohmann::json::array();
    for (const auto& t : batch.tracks) {
        tracksJson.push_back(core::trackToJson(t));
    }

    PlaybackContext ctx;
    ctx.kind = "wave";
    ctx.title = "Моя волна";
    {
        std::scoped_lock lock(activeTrackMutex_);
        activeContext_ = std::move(ctx);
    }
    queue_.setQueue(batch.tracks, 0);
    emit("waveLoaded", {
        {"tracks", std::move(tracksJson)},
        {"basis", batch.basis},
        {"tasteArtists", batch.tasteArtists},
        {"tasteGenres", batch.tasteGenres},
        {"append", false},
        {"error", batch.error},
    });
    emitTasteProfileState(scClient_.currentTasteProfile());
    emitQueueState();
    playCurrentInQueue();
}

void AppController::maybeRefillWaveQueue() {
    if (shuttingDown_.load()) return;

    int64_t seedTrackId = 0;
    {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeContext_.kind != "wave") return;
        if (activeTrack_) seedTrackId = activeTrack_->id;
    }

    if (queue_.remainingCount() > 4) return;
    if (waveRefillBusy_.exchange(true)) return;

    std::vector<int64_t> excludeIds;
    {
        std::scoped_lock lock(waveMutex_);
        excludeIds.assign(waveSeenIds_.begin(), waveSeenIds_.end());
    }
    for (const auto& qt : queue_.snapshot().tracks) {
        excludeIds.push_back(qt.id);
    }

    const auto batch = scClient_.fetchWaveBatch(excludeIds, seedTrackId, nullptr, false, waveMode_);
    waveRefillBusy_.store(false);

    if (shuttingDown_.load() || batch.tracks.empty()) return;

    {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeContext_.kind != "wave") return;
    }

    const auto appended = queue_.appendBatch(batch.tracks);
    if (appended.empty()) return;

    {
        std::scoped_lock lock(waveMutex_);
        for (const auto& t : appended) {
            waveSeenIds_.insert(t.id);
        }
    }

    nlohmann::json tracksJson = nlohmann::json::array();
    for (const auto& t : appended) {
        tracksJson.push_back(core::trackToJson(t));
    }

    emitQueueState();
    emit("waveLoaded", {
        {"tracks", std::move(tracksJson)},
        {"basis", batch.basis},
        {"append", true},
        {"error", ""},
    });
}

void AppController::handleLikes(const std::string& nextHref) {
    std::string err;
    const auto fc = scClient_.fetchLikes(nextHref, &err);
    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : fc.tracks) {
        tracks.push_back(core::trackToJson(t));
    }
    if (nextHref.empty() && err.empty()) {
        emit("likedIdsSynced", {{"ids", scClient_.likedTrackIdsSnapshot()}});
        std::optional<core::Track> active;
        {
            std::scoped_lock lock(activeTrackMutex_);
            active = activeTrack_;
        }
        if (active) {
            const bool syncedLike = scClient_.isTrackLikedLocal(active->id);
            if (syncedLike != active->liked) {
                {
                    std::scoped_lock lock(activeTrackMutex_);
                    if (activeTrack_ && activeTrack_->id == active->id) {
                        activeTrack_->liked = syncedLike;
                    }
                }
                queue_.updateTrackLike(active->id, syncedLike);
                emit("likeUpdated", {{"trackId", active->id}, {"liked", syncedLike}});
            }
        }
    }
    emit("likesLoaded", {
        {"tracks", std::move(tracks)},
        {"nextHref", fc.nextHref},
        {"append", !nextHref.empty()},
        {"error", err},
    });
}

void AppController::handleLibrary() {
    std::string err;
    const auto playlists = scClient_.fetchLibraryPlaylists(&err);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& pl : playlists) {
        arr.push_back(core::playlistToJson(pl, false));
    }
    emit("libraryLoaded", {
        {"playlists", std::move(arr)},
        {"error", err},
    });
}

void AppController::handleHistory() {
    std::string err;
    const auto tracks = scClient_.fetchPlayHistory(&err);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& t : tracks) {
        arr.push_back(core::trackToJson(t));
    }
    emit("historyLoaded", {
        {"tracks", std::move(arr)},
        {"error", err},
    });
}

void AppController::handleRecentMixes() {
    std::string err;
    const auto mixes = scClient_.fetchRecentMixes(&err);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& m : mixes) {
        arr.push_back(core::playlistToJson(m, false));
    }
    emit("recentMixesLoaded", {
        {"mixes", std::move(arr)},
        {"error", err},
    });
}

void AppController::handleClearHistory() {
    scClient_.clearPlayHistory();
    handleHistory();
    handleRecentMixes();
    emitToast("info", settings().language == "ru" ? "История очищена" : "History cleared");
}

void AppController::handlePlaylist(int64_t id, const std::string& urn, const std::string& permalinkUrl) {
    if (urn.rfind("local:custom_mix:", 0) == 0) {
        const std::string cid = urn.substr(17);
        const auto data = sessionStore_.loadCustomMixes();
        for (const auto& s : data.savedMixes) {
            if (s.id == cid) {
                emit("customMixGenerated", {{"mix", customMixToUiJson(s)}, {"error", ""}});
                return;
            }
        }
        for (const auto& h : data.mixHistory) {
            if (h.id == cid) {
                emit("customMixGenerated", {{"mix", customMixToUiJson(h)}, {"error", ""}});
                return;
            }
        }
    }
    std::string err;
    const auto pl = scClient_.fetchPlaylistDetail(id, urn, &err, permalinkUrl);
    if (!pl) {
        emit("playlistLoaded", {{"playlist", nullptr}, {"error", err}});
        return;
    }
    emit("playlistLoaded", {{"playlist", core::playlistToJson(*pl, true)}, {"error", ""}});
}

void AppController::handlePlayPlaylist(int64_t id, const std::string& urn, const std::string& permalinkUrl) {
    if (urn.rfind("local:custom_mix:", 0) == 0) {
        handlePlayCustomMix(urn.substr(17), 0, false);
        return;
    }
    std::string err;
    const auto pl = scClient_.fetchPlaylistDetail(id, urn, &err, permalinkUrl);
    if (!pl || pl->tracks.empty()) {
        emitToast("error", err.empty() ? (settings().language == "ru" ? "Плейлист пуст или недоступен" : "Playlist is empty or unavailable") : err);
        return;
    }
    consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
    scClient_.recordMixPlay(*pl);
    handleRecentMixes();
    {
        std::scoped_lock lock(activeTrackMutex_);
        activeContext_ = PlaybackContext{
            pl->isMix ? "mix" : (pl->isAlbum ? "album" : "playlist"),
            pl->id,
            pl->urn,
            pl->title,
            pl->permalinkUrl,
        };
    }
    queue_.setQueue(pl->tracks, 0);
    emitQueueState();
    playCurrentInQueue();
}

void AppController::handleArtist(int64_t userId) {
    const auto data = scClient_.fetchUserDetail(userId);
    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : data.tracks) {
        tracks.push_back(core::trackToJson(t));
    }
    nlohmann::json playlists = nlohmann::json::array();
    for (const auto& pl : data.playlists) {
        playlists.push_back(core::playlistToJson(pl, false));
    }
    emit("artistLoaded", {
        {"user", core::userToJson(data.user)},
        {"tracks", std::move(tracks)},
        {"playlists", std::move(playlists)},
        {"followed", scClient_.isArtistFollowedLocal(userId)},
        {"error", data.error},
    });
}

void AppController::handleStartStation(int64_t trackId) {
    std::string err;
    auto related = scClient_.fetchRelatedTracks(trackId, &err);
    if (related.empty()) {
        emitToast("error", err.empty() ? "No related tracks found for station" : err);
        return;
    }
    std::string stTitle = settings().language == "ru" ? "Радио по треку" : "Track station";
    std::optional<core::Track> src = scClient_.getCachedTrack(trackId);
    if (!src) {
        src = scClient_.fetchTrackDetail(trackId);
    }
    if (src && !src->title.empty()) {
        stTitle = (settings().language == "ru" ? "Радио: " : "Station: ") + src->title;
    }
    if (src && src->id > 0) {
        std::vector<soundcloud::SoundCloudClient::ScoredCandidateInput> pool;
        pool.reserve(related.size());
        for (size_t i = 0; i < related.size(); ++i) {
            const double bonus = std::max(4.0, 26.0 - static_cast<double>(i) * 0.65);
            pool.push_back(soundcloud::SoundCloudClient::ScoredCandidateInput{related[i], 1, bonus});
        }
        std::unordered_set<int64_t> excl{trackId};
        for (int64_t did : scClient_.dislikedTrackIdsSnapshot()) {
            excl.insert(did);
        }
        auto ranked = soundcloud::SoundCloudClient::rankSimilarCandidates(
            {{*src, 1.0}},
            std::move(pool),
            excl,
            {},
            40,
            2,
            2.0,
            4,
            -12.0,
            2);
        if (!ranked.empty()) {
            related = std::move(ranked);
        }
    }
    {
        std::scoped_lock lock(activeTrackMutex_);
        activeContext_ = PlaybackContext{"station", trackId, "", stTitle, ""};
    }
    queue_.setQueue(std::move(related), 0);
    emitQueueState();
    playCurrentInQueue();
    emitToast("info", settings().language == "ru" ? "Запущено радио по треку" : "Started track station");
}

void AppController::handleLoadRelated(int64_t trackId) {
    std::string err;
    const auto related = scClient_.fetchRelatedTracks(trackId, &err);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& t : related) {
        arr.push_back(core::trackToJson(t));
    }
    emit("relatedLoaded", {
        {"trackId", trackId},
        {"tracks", std::move(arr)},
        {"error", err},
    });
}

void AppController::emitTasteProfileState(const soundcloud::TasteProfileSnapshot& snap) {
    emit("tasteProfileUpdated", {
        {"updatedAtSec", snap.updatedAtSec},
        {"nextRefreshSec", snap.updatedAtSec > 0 ? (snap.updatedAtSec + soundcloud::SoundCloudClient::kTasteRefreshIntervalSec) : 0},
        {"intervalHours", 12},
        {"artists", snap.artistNames},
        {"genres", snap.genres},
    });
}

void AppController::syncTasteAndEmit(bool forceRefresh) {
    const auto snap = scClient_.refreshTasteProfile(forceRefresh);
    emitTasteProfileState(snap);
}

void AppController::ensureBackgroundTasteSyncScheduled() {
    platform::ensureTasteRefreshScheduled();
}

void AppController::emitCustomMixesState() {
    const auto data = sessionStore_.loadCustomMixes();
    nlohmann::json savedArr = nlohmann::json::array();
    for (const auto& m : data.savedMixes) {
        savedArr.push_back(customMixToUiJson(m));
    }
    nlohmann::json histArr = nlohmann::json::array();
    for (const auto& m : data.mixHistory) {
        histArr.push_back(customMixToUiJson(m));
    }
    emit("customMixesUpdated", {
        {"savedMixes", std::move(savedArr)},
        {"mixHistory", std::move(histArr)},
    });
}

void AppController::handleSearchMixCandidates(const std::string& query) {
    if (query.empty()) {
        emit("mixCandidatesLoaded", {{"query", ""}, {"tracks", nlohmann::json::array()}, {"error", ""}});
        return;
    }
    std::string err;
    const auto fc = scClient_.search(query, "tracks", "", &err);
    std::vector<core::Track> combined;
    std::unordered_set<int64_t> seenIds;

    const std::string lowerQ = toLowerAscii(query);
    for (const auto& ht : sessionStore_.loadLocalHistory()) {
        const std::string hay = toLowerAscii(ht.title + " " + ht.artistName);
        if (ht.id > 0 && ht.isPlayable() && hay.find(lowerQ) != std::string::npos && seenIds.insert(ht.id).second) {
            combined.push_back(ht);
            if (combined.size() >= 3) break;
        }
    }
    for (const auto& t : fc.tracks) {
        if (t.id > 0 && t.isPlayable() && seenIds.insert(t.id).second) {
            combined.push_back(t);
            if (combined.size() >= 10) break;
        }
    }

    nlohmann::json arr = nlohmann::json::array();
    for (const auto& t : combined) {
        arr.push_back(core::trackToJson(t));
    }
    emit("mixCandidatesLoaded", {
        {"query", query},
        {"tracks", std::move(arr)},
        {"error", combined.empty() ? err : ""},
    });
}

void AppController::handleGenerateCustomMix(
    const std::string& query,
    const std::vector<int64_t>& seedTrackIds,
    const std::string& customTitle,
    bool autoPlay,
    const std::vector<int64_t>& excludeTrackIds,
    bool shuffleOrder) {
    auto built = scClient_.buildTrackStyleMix(seedTrackIds, query, 68, excludeTrackIds, shuffleOrder);
    if (built.tracks.empty()) {
        const std::string errMsg = !built.error.empty()
            ? built.error
            : (settings().language == "ru" ? "Не удалось найти похожие треки" : "Could not build mix for this track");
        emit("customMixGenerated", {{"mix", nullptr}, {"error", errMsg}});
        emitToast("error", errMsg);
        return;
    }

    const auto nowMs = std::chrono::duration_cast<std::chrono::milliseconds>(
                           std::chrono::system_clock::now().time_since_epoch())
                           .count();
    soundcloud::CustomMixEntry entry;
    entry.id = "cmix_" + std::to_string(nowMs);
    entry.query = built.resolvedQuery;
    entry.seeds = std::move(built.seeds);
    entry.tracks = std::move(built.tracks);
    entry.createdAtSec = nowMs / 1000;
    entry.saved = false;

    if (!customTitle.empty()) {
        entry.title = customTitle;
    } else if (!entry.seeds.empty()) {
        entry.title = entry.seeds[0].title;
    } else {
        entry.title = !entry.query.empty() ? entry.query : "Custom Mix";
    }

    for (const auto& s : entry.seeds) {
        if (!s.artworkUrl.empty()) {
            entry.artworkUrl = s.artworkUrl;
            break;
        }
    }
    if (entry.artworkUrl.empty()) {
        for (const auto& t : entry.tracks) {
            if (!t.artworkUrl.empty()) {
                entry.artworkUrl = t.artworkUrl;
                break;
            }
        }
    }

    sessionStore_.recordCustomMixHistory(entry);
    emit("customMixGenerated", {
        {"mix", customMixToUiJson(entry)},
        {"error", ""},
    });
    emitCustomMixesState();

    if (autoPlay) {
        handlePlayCustomMix(entry.id, 0, false);
    }
}

void AppController::handleSaveCustomMix(const std::string& id, const std::string& customTitle) {
    const auto data = sessionStore_.loadCustomMixes();
    std::optional<soundcloud::CustomMixEntry> target;
    for (const auto& h : data.mixHistory) {
        if (h.id == id) {
            target = h;
            break;
        }
    }
    if (!target) {
        for (const auto& s : data.savedMixes) {
            if (s.id == id) {
                target = s;
                break;
            }
        }
    }
    if (!target) {
        emitToast("error", settings().language == "ru" ? "Сборник не найден" : "Mix not found");
        return;
    }
    if (!customTitle.empty()) {
        target->title = customTitle;
    }
    if (sessionStore_.saveCustomMix(*target)) {
        emitCustomMixesState();
        emitToast("info", settings().language == "ru" ? "Сборник сохранён" : "Collection saved");
    }
}

void AppController::handleDeleteSavedCustomMix(const std::string& id) {
    if (sessionStore_.removeSavedCustomMix(id)) {
        emitCustomMixesState();
        emitToast("info", settings().language == "ru" ? "Удалено из сохранённых" : "Removed from saved");
    }
}

void AppController::handleDeleteCustomMixHistory(const std::string& id) {
    if (sessionStore_.removeCustomMixHistoryItem(id)) {
        emitCustomMixesState();
    }
}

void AppController::handleClearCustomMixHistory() {
    sessionStore_.clearCustomMixHistory();
    emitCustomMixesState();
    emitToast("info", settings().language == "ru" ? "История сборок очищена" : "Mix history cleared");
}

void AppController::handlePlayCustomMix(const std::string& id, size_t startIndex, bool shuffle) {
    const auto data = sessionStore_.loadCustomMixes();
    std::optional<soundcloud::CustomMixEntry> target;
    for (const auto& s : data.savedMixes) {
        if (s.id == id) {
            target = s;
            break;
        }
    }
    if (!target) {
        for (const auto& h : data.mixHistory) {
            if (h.id == id) {
                target = h;
                break;
            }
        }
    }
    if (!target || target->tracks.empty()) {
        emitToast("error", settings().language == "ru" ? "Сборник пуст или не найден" : "Collection is empty");
        return;
    }
    const size_t safeIdx = startIndex < target->tracks.size() ? startIndex : 0;
    queue_.setShuffle(shuffle);
    {
        std::scoped_lock lock(activeTrackMutex_);
        activeContext_ = PlaybackContext{"mix", 0, "local:custom_mix:" + target->id, target->title, ""};
        pendingRestoreTrackId_ = 0;
        pendingRestorePosSec_ = 0.0;
    }
    queue_.setQueue(target->tracks, static_cast<int>(safeIdx));
    emitQueueState();
    playCurrentInQueue();
}

void AppController::handleLoadTrackExtras(int64_t trackId) {
    auto detail = scClient_.fetchTrackDetail(trackId);
    if (detail && detail->id > 0) {
        {
            std::scoped_lock lock(activeTrackMutex_);
            if (activeTrack_ && activeTrack_->id == detail->id) {
                detail->liked = activeTrack_->liked || detail->liked;
                detail->reposted = activeTrack_->reposted || detail->reposted || scClient_.isTrackRepostedLocal(detail->id);
                detail->offlineCached = activeTrack_->offlineCached || scClient_.isTrackOfflineLocal(detail->id);
                *activeTrack_ = *detail;
            }
        }
        emit("trackDetailLoaded", {
            {"track", core::trackToJson(*detail)},
            {"artistFollowed", scClient_.isArtistFollowedLocal(detail->artistId)},
        });
    }
    handleLoadRelated(trackId);
    handleLoadComments(trackId, "");
}

void AppController::handleLoadComments(int64_t trackId, const std::string& nextHref) {
    std::string err;
    const auto cc = scClient_.fetchTrackComments(trackId, nextHref, &err);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& c : cc.comments) {
        arr.push_back(core::commentToJson(c));
    }
    emit("commentsLoaded", {
        {"trackId", trackId},
        {"comments", std::move(arr)},
        {"nextHref", cc.nextHref},
        {"append", !nextHref.empty()},
        {"error", err},
    });
}

void AppController::handleSearch(const std::string& query, const std::string& category, const std::string& nextHref) {
    if (nextHref.empty() && looksLikeSoundCloudUrl(query)) {
        handleResolveUrl(query);
        return;
    }
    std::string err;
    const auto fc = scClient_.search(query, category, nextHref, &err);
    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : fc.tracks) tracks.push_back(core::trackToJson(t));
    nlohmann::json playlists = nlohmann::json::array();
    for (const auto& p : fc.playlists) playlists.push_back(core::playlistToJson(p, false));
    nlohmann::json users = nlohmann::json::array();
    for (const auto& u : fc.users) users.push_back(core::userToJson(u));

    emit("searchLoaded", {
        {"query", query},
        {"category", category},
        {"tracks", std::move(tracks)},
        {"playlists", std::move(playlists)},
        {"users", std::move(users)},
        {"nextHref", fc.nextHref},
        {"append", !nextHref.empty()},
        {"error", err},
    });
}

void AppController::handleSearchSuggestions(const std::string& query) {
    std::string err;
    const auto suggestions = scClient_.searchSuggestions(query, 8, &err);
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& s : suggestions) arr.push_back(s);
    emit("searchSuggestionsLoaded", {
        {"query", query},
        {"suggestions", std::move(arr)},
    });
}

void AppController::handleResolveUrl(const std::string& url) {
    const auto res = scClient_.resolveUrl(url);
    if (!res.error.empty() || res.kind.empty()) {
        emitToast("error", res.error.empty() ? (settings().language == "ru" ? "Не удалось открыть ссылку SoundCloud" : "Could not open SoundCloud link") : res.error);
        return;
    }
    if (res.kind == "track" && res.track) {
        {
            std::scoped_lock lock(activeTrackMutex_);
            activeContext_ = PlaybackContext{"url", res.track->id, res.track->urn, res.track->title, res.track->permalinkUrl};
        }
        queue_.setQueue({*res.track}, 0);
        emitQueueState();
        persistQueueState();
        emit("urlResolved", {{"kind", "track"}, {"track", core::trackToJson(*res.track)}});
        playCurrentInQueue();
    } else if (res.kind == "playlist" && res.playlist) {
        emit("playlistLoaded", {{"playlist", core::playlistToJson(*res.playlist, true)}, {"error", ""}});
        emit("urlResolved", {{"kind", "playlist"}, {"playlist", core::playlistToJson(*res.playlist, false)}});
    } else if (res.kind == "user" && res.userDetail) {
        nlohmann::json tracks = nlohmann::json::array();
        for (const auto& t : res.userDetail->tracks) tracks.push_back(core::trackToJson(t));
        nlohmann::json playlists = nlohmann::json::array();
        for (const auto& pl : res.userDetail->playlists) playlists.push_back(core::playlistToJson(pl, false));
        emit("artistLoaded", {
            {"user", core::userToJson(res.userDetail->user)},
            {"tracks", std::move(tracks)},
            {"playlists", std::move(playlists)},
            {"error", res.userDetail->error},
        });
        emit("urlResolved", {{"kind", "user"}, {"user", core::userToJson(res.userDetail->user)}});
    }
}

void AppController::applyTrackLikedState(int64_t trackId, bool like) {
    scClient_.markTrackLikedLocal(trackId, like);
    queue_.updateTrackLike(trackId, like);
    nlohmann::json trJson = nullptr;
    {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeTrack_ && activeTrack_->id == trackId) {
            activeTrack_->liked = like;
            trJson = core::trackToJson(*activeTrack_);
        }
    }
    if (trJson.is_null()) {
        if (auto cached = scClient_.getCachedTrack(trackId)) {
            cached->liked = like;
            trJson = core::trackToJson(*cached);
        }
    }
    emit("likeUpdated", {
        {"trackId", trackId},
        {"liked", like},
        {"track", trJson},
    });
}

std::optional<PendingLikeVerification> AppController::peekPendingVerifyLike() const {
    std::scoped_lock lock(verifyMutex_);
    return pendingVerifyLike_;
}

void AppController::onVerifyLikeCompleted(int64_t trackId, bool like, int statusCode, const std::string& err) {
    {
        std::scoped_lock lock(verifyMutex_);
        if (pendingVerifyLike_ && pendingVerifyLike_->trackId == trackId) {
            pendingVerifyLike_.reset();
        }
    }
    if (statusCode >= 200 && statusCode < 300) {
        applyTrackLikedState(trackId, like);
        emitToast("info", settings().language == "ru"
                              ? (like ? "Лайк поставлен" : "Лайк убран")
                              : (like ? "Track liked" : "Like removed"));
    } else {
        emit("likeFailed", {{"trackId", trackId}});
        if (statusCode > 0 || !err.empty()) {
            emitToast("error", err.empty() ? ("HTTP " + std::to_string(statusCode)) : err);
        }
    }
}

void AppController::onVerifyLikeCancelled() {
    int64_t tid = 0;
    {
        std::scoped_lock lock(verifyMutex_);
        if (pendingVerifyLike_) {
            tid = pendingVerifyLike_->trackId;
            pendingVerifyLike_.reset();
        }
    }
    if (tid > 0) {
        emit("likeFailed", {{"trackId", tid}});
    }
}

void AppController::applyTrackRepostedState(int64_t trackId, bool reposted) {
    scClient_.markTrackRepostedLocal(trackId, reposted);
    queue_.updateTrackRepost(trackId, reposted);
    {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeTrack_ && activeTrack_->id == trackId) {
            activeTrack_->reposted = reposted;
        }
    }
    emit("repostUpdated", {{"trackId", trackId}, {"reposted", reposted}});
}

void AppController::applyTrackOfflineState(int64_t trackId, bool offline) {
    scClient_.markTrackOfflineLocal(trackId, offline);
    queue_.updateTrackOffline(trackId, offline);
    {
        std::scoped_lock lock(activeTrackMutex_);
        if (activeTrack_ && activeTrack_->id == trackId) {
            activeTrack_->offlineCached = offline;
        }
    }
}

void AppController::handleToggleLike(int64_t trackId, bool like) {
    int64_t meId = 0;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) {
            meId = currentUser_->id;
        }
    }
    if (meId <= 0) {
        emit("likeFailed", {{"trackId", trackId}});
        emitToast("info", settings().language == "ru" ? "Войдите в аккаунт SoundCloud, чтобы ставить лайки" : "Sign in to like tracks");
        return;
    }

    const std::string likeUrl = scClient_.buildLikeUrl(meId, trackId);
    const std::string token = scClient_.oauthToken();
    BrowserApiFn apiFn;
    {
        std::scoped_lock lock(cbMutex_);
        apiFn = browserApi_;
    }

    if (apiFn) {
        apiFn(likeUrl, like ? "PUT" : "DELETE", token, "",
            [this, trackId, like, likeUrl, token](int statusCode, const std::string& err, const std::string& /*challengeUrl*/, const std::string& /*respBody*/) {
                if (statusCode >= 200 && statusCode < 300) {
                    {
                        std::scoped_lock lock(verifyMutex_);
                        if (pendingVerifyLike_ && pendingVerifyLike_->trackId == trackId) {
                            pendingVerifyLike_.reset();
                        }
                    }
                    applyTrackLikedState(trackId, like);
                } else if (statusCode == 403) {
                    // DataDome sometimes answers with a captcha challenge although the write
                    // already landed on the server. Verify the actual state before failing.
                    bool applied = false;
                    for (int attempt = 0; attempt < 2 && !applied; ++attempt) {
                        scClient_.refreshLikedIds();
                        applied = (scClient_.isTrackLikedLocal(trackId) == like);
                        if (!applied && attempt == 0) {
                            std::this_thread::sleep_for(std::chrono::milliseconds(400));
                        }
                    }
                    if (applied) {
                        {
                            std::scoped_lock lock(verifyMutex_);
                            if (pendingVerifyLike_ && pendingVerifyLike_->trackId == trackId) {
                                pendingVerifyLike_.reset();
                            }
                        }
                        emit("likedIdsSynced", {{"ids", scClient_.likedTrackIdsSnapshot()}});
                        applyTrackLikedState(trackId, like);
                        return;
                    }
                    {
                        std::scoped_lock lock(verifyMutex_);
                        pendingVerifyLike_ = PendingLikeVerification{trackId, like, likeUrl, token};
                    }
                    emit("likeFailed", {{"trackId", trackId}});
                    const std::string msg = settings().language == "ru"
                                                ? "SoundCloud запросил проверку браузера. Нажмите «Проверить» для подтверждения лайка."
                                                : "SoundCloud requested browser verification. Click Verify to complete your like.";
                    emitToast("error", msg, "https://soundcloud.com/discover");
                } else {
                    emit("likeFailed", {{"trackId", trackId}});
                    const std::string msg = err.empty() ? ("HTTP " + std::to_string(statusCode)) : err;
                    emitToast("error", msg);
                }
            });
        return;
    }

    std::string err;
    if (scClient_.setTrackLike(meId, trackId, like, &err)) {
        applyTrackLikedState(trackId, like);
    } else {
        emit("likeFailed", {{"trackId", trackId}});
        emitToast("error", err.empty() ? "Failed to update like" : err);
    }
}

void AppController::handleSaveOffline(int64_t trackId) {
    std::optional<core::Track> target = scClient_.getCachedTrack(trackId);
    if (!target) {
        target = scClient_.fetchTrackDetail(trackId);
    }
    if (!target || target->id <= 0) {
        emitToast("error", settings().language == "ru" ? "Трек недоступен для сохранения" : "Track unavailable for offline save");
        return;
    }
    const auto destNoExt = paths_.offlineDir / std::to_wstring(trackId);
    std::filesystem::path savedPath;
    std::string fmt;
    std::string err;
    if (!scClient_.downloadTrackToFile(*target, destNoExt, savedPath, fmt, err)) {
        emitToast("error", err.empty() ? "Download failed" : err);
        return;
    }
    std::error_code ec;
    const int64_t sizeBytes = static_cast<int64_t>(std::filesystem::file_size(savedPath, ec));
    const auto u8Path = savedPath.u8string();
    std::string utf8Path(reinterpret_cast<const char*>(u8Path.data()), u8Path.size());

    soundcloud::OfflineTrackEntry entry;
    entry.track = *target;
    entry.track.offlineCached = true;
    entry.localPath = std::move(utf8Path);
    entry.format = fmt;
    entry.sizeBytes = sizeBytes;
    sessionStore_.saveOfflineTrack(entry);

    applyTrackOfflineState(trackId, true);
    handleLoadOffline();
    emit("offlineTrackChanged", {{"trackId", trackId}, {"offline", true}});
    emitToast("info", settings().language == "ru" ? "Сохранено офлайн" : "Saved for offline playback");
}

void AppController::handleRemoveOffline(int64_t trackId) {
    if (sessionStore_.removeOfflineTrack(trackId)) {
        applyTrackOfflineState(trackId, false);
        handleLoadOffline();
        emit("offlineTrackChanged", {{"trackId", trackId}, {"offline", false}});
        emitToast("info", settings().language == "ru" ? "Удалено из офлайн-библиотеки" : "Removed from offline library");
    }
}

void AppController::handleLoadOffline() {
    const auto entries = sessionStore_.loadOfflineTracks();
    nlohmann::json arr = nlohmann::json::array();
    int64_t totalBytes = 0;
    for (const auto& e : entries) {
        totalBytes += e.sizeBytes;
        core::Track tr = e.track;
        tr.liked = scClient_.isTrackLikedLocal(tr.id);
        tr.reposted = scClient_.isTrackRepostedLocal(tr.id);
        tr.offlineCached = true;
        nlohmann::json tj = core::trackToJson(tr);
        tj["offlineFormat"] = e.format;
        tj["offlineSizeBytes"] = e.sizeBytes;
        arr.push_back(std::move(tj));
    }
    emit("offlineLoaded", {
        {"tracks", std::move(arr)},
        {"totalBytes", totalBytes},
    });
}

void AppController::handleExportTrack(int64_t trackId) {
    std::optional<core::Track> target = scClient_.getCachedTrack(trackId);
    if (!target) {
        target = scClient_.fetchTrackDetail(trackId);
    }
    if (!target || target->id <= 0) {
        emitToast("error", settings().language == "ru" ? "Не удалось экспортировать трек" : "Unable to export track");
        return;
    }
    const auto exportDir = platform::getMusicExportDir();
    const std::string baseName = sanitizeFilenameUtf8(
        target->artistName.empty() ? target->title : (target->artistName + " - " + target->title));
    const auto targetNoExt = exportDir / pathFromUtf8(baseName);

    std::filesystem::path savedPath;
    std::string fmt;
    std::string err;
    if (auto off = sessionStore_.findOfflineTrack(trackId)) {
        fmt = off->format.empty() ? "mp3" : off->format;
        savedPath = std::filesystem::path(targetNoExt.wstring() + (fmt == "m4a" ? L".m4a" : L".mp3"));
        std::error_code ec;
        std::filesystem::copy_file(pathFromUtf8(off->localPath), savedPath,
                                   std::filesystem::copy_options::overwrite_existing, ec);
        if (ec) err = "Failed to copy offline file";
    } else {
        (void)scClient_.downloadTrackToFile(*target, targetNoExt, savedPath, fmt, err);
    }

    if (!err.empty() || savedPath.empty()) {
        emitToast("error", err.empty() ? "Export failed" : err);
        return;
    }
    emitToast("info", (settings().language == "ru" ? "Экспортировано в Музыка\\Aswain: " : "Exported to Music\\Aswain: ") +
                          baseName + "." + fmt);
}

void AppController::handleLoadStats() {
    const auto st = sessionStore_.loadStats();
    nlohmann::json tracksArr = nlohmann::json::array();
    for (const auto& t : st.topTracks) {
        nlohmann::json tj = core::trackToJson(t.track);
        tj["playCount"] = t.playCount;
        tracksArr.push_back(std::move(tj));
    }
    nlohmann::json artistsArr = nlohmann::json::array();
    for (const auto& a : st.topArtists) {
        artistsArr.push_back({
            {"artistId", a.artistId},
            {"artistName", a.artistName},
            {"avatarUrl", a.avatarUrl},
            {"playCount", a.playCount},
            {"durationMs", a.durationMs},
        });
    }
    nlohmann::json mixesArr = nlohmann::json::array();
    for (const auto& m : st.topMixes) {
        mixesArr.push_back({
            {"id", m.id},
            {"urn", m.urn},
            {"title", m.title},
            {"artworkUrl", m.artworkUrl},
            {"isAlbum", m.isAlbum},
            {"isMix", m.isMix},
            {"playCount", m.playCount},
        });
    }
    emit("statsLoaded", {
        {"totalPlays", st.totalPlays},
        {"totalDurationMs", st.totalDurationMs},
        {"uniqueTracks", st.uniqueTracks},
        {"uniqueArtists", st.uniqueArtists},
        {"topTracks", std::move(tracksArr)},
        {"topArtists", std::move(artistsArr)},
        {"topMixes", std::move(mixesArr)},
    });
}

void AppController::handleClearStats() {
    sessionStore_.clearStats();
    handleLoadStats();
    emitToast("info", settings().language == "ru" ? "Статистика очищена" : "Listening stats cleared");
}

void AppController::executeBrowserWrite(
    const std::string& url,
    const std::string& method,
    const std::string& body,
    std::function<void(const std::string& responseBody)> onSuccess,
    std::function<void(int statusCode, const std::string& error)> onError) {
    const std::string token = scClient_.oauthToken();
    BrowserApiFn apiFn;
    {
        std::scoped_lock lock(cbMutex_);
        apiFn = browserApi_;
    }

    if (apiFn) {
        apiFn(url, method, token, body,
            [this, onSuccess = std::move(onSuccess), onError = std::move(onError)](
                int statusCode,
                const std::string& err,
                const std::string& /*challengeUrl*/,
                const std::string& respBody) {
                if (statusCode >= 200 && statusCode < 300) {
                    if (onSuccess) onSuccess(respBody);
                } else if (statusCode == 403) {
                    if (onError) onError(statusCode, err);
                    const std::string msg = settings().language == "ru"
                                                ? "SoundCloud запросил проверку браузера. Нажмите «Проверить» и повторите действие."
                                                : "SoundCloud requested browser verification. Click Verify and retry.";
                    emitToast("error", msg, "https://soundcloud.com/discover");
                } else {
                    if (onError) onError(statusCode, err);
                    const std::string msg = err.empty() ? ("HTTP " + std::to_string(statusCode)) : err;
                    emitToast("error", msg);
                }
            });
        return;
    }

    std::string respBody;
    std::string err;
    if (scClient_.sendJsonRequest(method, url, body, &respBody, &err)) {
        if (onSuccess) onSuccess(respBody);
    } else {
        if (onError) onError(0, err);
        emitToast("error", err.empty() ? "Request failed" : err);
    }
}

void AppController::handleToggleFollow(int64_t artistId, bool follow) {
    int64_t meId = 0;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) meId = currentUser_->id;
    }
    if (meId <= 0) {
        emitToast("info", settings().language == "ru" ? "Войдите в аккаунт SoundCloud, чтобы подписываться на артистов" : "Sign in to follow artists");
        return;
    }
    executeBrowserWrite(
        scClient_.buildFollowUrl(artistId),
        follow ? "PUT" : "DELETE",
        follow ? "{}" : "",
        [this, artistId, follow](const std::string&) {
            scClient_.markArtistFollowedLocal(artistId, follow);
            emit("followUpdated", {{"artistId", artistId}, {"userId", artistId}, {"followed", follow}});
            emitToast("info", settings().language == "ru"
                                  ? (follow ? "Вы подписались на артиста" : "Подписка отменена")
                                  : (follow ? "Artist followed" : "Unfollowed"));
        },
        [this, artistId](int, const std::string&) {
            emit("followFailed", {{"artistId", artistId}});
        });
}

void AppController::handleToggleRepost(int64_t trackId, bool repost) {
    int64_t meId = 0;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) meId = currentUser_->id;
    }
    if (meId <= 0) {
        emitToast("info", settings().language == "ru" ? "Войдите в аккаунт SoundCloud, чтобы делать репосты" : "Sign in to repost tracks");
        return;
    }
    executeBrowserWrite(
        scClient_.buildRepostUrl(trackId),
        repost ? "PUT" : "DELETE",
        repost ? "{}" : "",
        [this, trackId, repost](const std::string&) {
            applyTrackRepostedState(trackId, repost);
            emitToast("info", settings().language == "ru"
                                  ? (repost ? "Трек репостнут" : "Репост удалён")
                                  : (repost ? "Track reposted" : "Repost removed"));
        },
        [this, trackId](int, const std::string&) {
            emit("repostFailed", {{"trackId", trackId}});
        });
}

void AppController::handleDislikeTrack(int64_t trackId, bool disliked) {
    scClient_.setTrackDisliked(trackId, disliked);
    emit("dislikeUpdated", {
        {"trackId", trackId},
        {"disliked", disliked},
        {"dislikedCount", scClient_.dislikedTracksCount()},
    });

    if (disliked) {
        bool isWaveCtx = false;
        int64_t activeId = 0;
        {
            std::scoped_lock lock(activeTrackMutex_);
            isWaveCtx = (activeContext_.kind == "wave");
            if (activeTrack_) activeId = activeTrack_->id;
        }

        if (isWaveCtx || activeId == trackId) {
            bool skipped = false;
            if (activeId == trackId) {
                if (auto next = queue_.next(true)) {
                    playTrackObject(*next);
                    skipped = true;
                }
            }
            const auto snap = queue_.snapshot();
            for (int i = static_cast<int>(snap.tracks.size()) - 1; i >= 0; --i) {
                if (snap.tracks[static_cast<size_t>(i)].id == trackId) {
                    queue_.removeAt(static_cast<size_t>(i));
                }
            }
            emitQueueState();
            if (!skipped && activeId == trackId) {
                if (isWaveCtx) {
                    handleStartWave(0);
                } else {
                    audio_.stop();
                }
            } else if (isWaveCtx) {
                postTask([this]() { maybeRefillWaveQueue(); });
            }
        }
        emitToast("info", settings().language == "ru" ? "Трек скрыт из рекомендаций" : "Track hidden from My Wave");
    } else {
        emitToast("info", settings().language == "ru" ? "Ограничение для трека снято" : "Track unhidden");
    }
}

void AppController::handleClearDisliked() {
    scClient_.clearDislikedTracks();
    emit("dislikedCleared", {{"dislikedCount", 0}});
    emitToast("info", settings().language == "ru" ? "Список скрытых треков очищен" : "Hidden tracks cleared");
}

void AppController::handlePostComment(int64_t trackId, const std::string& body, int64_t timestampMs) {
    std::optional<core::User> meCopy;
    {
        std::scoped_lock lock(userMutex_);
        meCopy = currentUser_;
    }
    if (!meCopy || meCopy->id <= 0) {
        emitToast("info", settings().language == "ru" ? "Войдите в аккаунт SoundCloud, чтобы оставлять комментарии" : "Sign in to post comments");
        emit("commentPostFailed", {{"trackId", trackId}});
        return;
    }

    nlohmann::json reqBody{{"comment", {{"body", body}}}};
    if (timestampMs >= 0) {
        reqBody["comment"]["timestamp"] = timestampMs;
    }

    executeBrowserWrite(
        scClient_.buildPostCommentUrl(trackId),
        "POST",
        core::safeJsonDump(reqBody),
        [this, trackId, body, timestampMs, meCopy](const std::string& respBody) {
            core::Comment c;
            try {
                c = core::parseCommentJson(nlohmann::json::parse(respBody));
            } catch (...) {
            }
            if (c.body.empty()) c.body = body;
            if (c.timestampMs < 0 && timestampMs >= 0) c.timestampMs = timestampMs;
            if (c.userId <= 0) c.userId = meCopy->id;
            if (c.username.empty()) c.username = meCopy->username;
            if (c.avatarUrl.empty()) c.avatarUrl = meCopy->avatarUrl;

            {
                std::scoped_lock lock(activeTrackMutex_);
                if (activeTrack_ && activeTrack_->id == trackId) {
                    activeTrack_->commentCount += 1;
                }
            }
            emit("commentAdded", {{"trackId", trackId}, {"comment", core::commentToJson(c)}});
            emitToast("info", settings().language == "ru" ? "Комментарий опубликован" : "Comment posted");
        },
        [this, trackId](int, const std::string&) {
            emit("commentPostFailed", {{"trackId", trackId}});
        });
}

void AppController::handleDeleteComment(int64_t trackId, int64_t commentId) {
    executeBrowserWrite(
        scClient_.buildDeleteCommentUrl(commentId),
        "DELETE",
        "",
        [this, trackId, commentId](const std::string&) {
            {
                std::scoped_lock lock(activeTrackMutex_);
                if (activeTrack_ && activeTrack_->id == trackId && activeTrack_->commentCount > 0) {
                    activeTrack_->commentCount -= 1;
                }
            }
            emit("commentDeleted", {{"trackId", trackId}, {"commentId", commentId}});
            emitToast("info", settings().language == "ru" ? "Комментарий удалён" : "Comment deleted");
        },
        [](int, const std::string&) {});
}

void AppController::handleCreatePlaylist(const std::string& title, bool isPublic, int64_t initialTrackId) {
    int64_t meId = 0;
    {
        std::scoped_lock lock(userMutex_);
        if (currentUser_) meId = currentUser_->id;
    }
    if (meId <= 0) {
        emitToast("info", settings().language == "ru" ? "Войдите в аккаунт SoundCloud" : "Sign in required");
        return;
    }

    std::vector<int64_t> ids;
    if (initialTrackId > 0) ids.push_back(initialTrackId);

    nlohmann::json reqBody{
        {"playlist", {
            {"title", title},
            {"sharing", isPublic ? "public" : "private"},
            {"tracks", ids},
        }},
    };

    executeBrowserWrite(
        scClient_.buildCreatePlaylistUrl(),
        "POST",
        core::safeJsonDump(reqBody),
        [this, title, initialTrackId](const std::string& respBody) {
            core::Playlist created;
            try {
                created = core::parsePlaylistJson(nlohmann::json::parse(respBody));
            } catch (...) {
            }
            if (created.id > 0) {
                emit("playlistCreated", {{"playlist", core::playlistToJson(created, true)}});
            }
            handleLibrary();
            const bool ru = (settings().language == "ru");
            if (initialTrackId > 0) {
                emitToast("info", ru ? ("Плейлист «" + title + "» создан и трек добавлен") : ("Playlist created & track added"));
            } else {
                emitToast("info", ru ? ("Плейлист «" + title + "» создан") : ("Playlist created"));
            }
        },
        [](int, const std::string&) {});
}

void AppController::handleModifyPlaylistTrack(int64_t playlistId, int64_t trackId, bool add) {
    std::string err;
    const auto pl = scClient_.fetchPlaylistDetail(playlistId, "", &err);
    if (!pl) {
        emitToast("error", err.empty() ? "Failed to load playlist" : err);
        return;
    }

    std::vector<int64_t> ids;
    bool alreadyExists = false;
    for (const auto& t : pl->tracks) {
        if (t.id <= 0) continue;
        if (t.id == trackId) {
            alreadyExists = true;
            if (!add) continue;
        }
        ids.push_back(t.id);
    }
    if (add && alreadyExists) {
        emitToast("info", settings().language == "ru" ? "Трек уже в этом плейлисте" : "Track is already in this playlist");
        return;
    }
    if (add) {
        ids.push_back(trackId);
    }

    nlohmann::json reqBody{{"playlist", {{"tracks", ids}}}};
    executeBrowserWrite(
        scClient_.buildPlaylistUrl(playlistId),
        "PUT",
        core::safeJsonDump(reqBody),
        [this, playlistId, add](const std::string&) {
            scClient_.invalidatePlaylistCache(playlistId);
            handlePlaylist(playlistId, "");
            handleLibrary();
            emitToast("info", settings().language == "ru"
                                  ? (add ? "Трек добавлен в плейлист" : "Трек удалён из плейлиста")
                                  : (add ? "Added to playlist" : "Removed from playlist"));
        },
        [](int, const std::string&) {});
}

void AppController::handleDeletePlaylist(int64_t playlistId) {
    executeBrowserWrite(
        scClient_.buildPlaylistUrl(playlistId),
        "DELETE",
        "",
        [this, playlistId](const std::string&) {
            scClient_.invalidatePlaylistCache(playlistId);
            handleLibrary();
            emit("playlistDeleted", {{"playlistId", playlistId}});
            emitToast("info", settings().language == "ru" ? "Плейлист удалён" : "Playlist deleted");
        },
        [](int, const std::string&) {});
}

void AppController::persistPlaybackState() {
    const auto snap = queue_.snapshot();
    if (snap.tracks.empty() || snap.currentIndex < 0) {
        return;
    }
    soundcloud::SavedPlaybackState state;
    state.tracks = snap.tracks;
    state.currentIndex = snap.currentIndex;
    state.shuffle = snap.shuffle;
    state.repeatMode = repeatModeToString(snap.repeat);

    const auto prog = audio_.progress();
    if (prog.state != audio::PlaybackState::Idle) {
        state.positionSec = prog.positionSec;
    } else {
        std::scoped_lock lock(activeTrackMutex_);
        if (pendingRestoreTrackId_ > 0) {
            state.positionSec = pendingRestorePosSec_;
        }
    }

    {
        std::scoped_lock lock(activeTrackMutex_);
        state.ctxKind = activeContext_.kind;
        state.ctxId = activeContext_.id;
        state.ctxUrn = activeContext_.urn;
        state.ctxTitle = activeContext_.title;
        state.ctxPermalinkUrl = activeContext_.permalinkUrl;
    }
    (void)scClient_.sessionStoreMut().savePlaybackState(state);
}

void AppController::restorePlaybackState() {
    auto saved = scClient_.sessionStoreMut().loadPlaybackState();
    if (saved.tracks.empty() || saved.currentIndex < 0 ||
        saved.currentIndex >= static_cast<int>(saved.tracks.size())) {
        emitQueueState();
        return;
    }

    PlaybackContext ctx;
    ctx.kind = saved.ctxKind;
    ctx.id = saved.ctxId;
    ctx.urn = saved.ctxUrn;
    ctx.title = saved.ctxTitle;
    ctx.permalinkUrl = saved.ctxPermalinkUrl;

    if (ctx.kind == "wave") {
        std::scoped_lock waveLock(waveMutex_);
        for (const auto& t : saved.tracks) {
            waveSeenIds_.insert(t.id);
        }
    }

    core::Track restoredTrack = saved.tracks[static_cast<size_t>(saved.currentIndex)];
    {
        std::scoped_lock lock(activeTrackMutex_);
        activeContext_ = ctx;
        activeTrack_ = restoredTrack;
        pendingRestoreTrackId_ = restoredTrack.id;
        pendingRestorePosSec_ = saved.positionSec;
        lastExtState_ = audio::PlaybackState::Paused;
        lastExtTrackId_ = restoredTrack.id;
    }

    queue_.setQueue(std::move(saved.tracks), saved.currentIndex);
    queue_.setShuffle(saved.shuffle);
    if (saved.repeatMode == "all") queue_.setRepeat(core::RepeatMode::All);
    else if (saved.repeatMode == "one") queue_.setRepeat(core::RepeatMode::One);
    else queue_.setRepeat(core::RepeatMode::Off);

    emitQueueState();
    emit("nowPlaying", {
        {"track", core::trackToJson(restoredTrack)},
        {"isSnipped", restoredTrack.isSnipped},
        {"codecLabel", ""},
        {"context", contextToJson(ctx)},
    });

    const double durSec = static_cast<double>(restoredTrack.durationMs) / 1000.0;
    emit("playbackProgress", {
        {"state", "paused"},
        {"positionSec", std::min(saved.positionSec, durSec > 0.0 ? durSec : saved.positionSec)},
        {"durationSec", durSec},
        {"bufferedSec", 0.0},
        {"errorMessage", ""},
    });

    if (!restoredTrack.waveformUrl.empty()) {
        const std::string wfUrl = restoredTrack.waveformUrl;
        const int64_t wfTrackId = restoredTrack.id;
        postTask([this, wfUrl, wfTrackId]() {
            const auto wf = scClient_.fetchWaveform(wfUrl);
            if (!wf.samples.empty()) {
                emit("waveformLoaded", {
                    {"trackId", wfTrackId},
                    {"samples", wf.samples},
                });
            }
        });
    }
}

void AppController::handleReportUiContext(const nlohmann::json& payload) {
    const std::string view = payload.value("view", "discover");
    const std::string title = payload.value("title", "");
    const std::string query = payload.value("query", "");
    const bool ru = (settings().language == "ru");

    std::string details = ru ? "В главном меню" : "Main menu";
    std::string st = ru ? "Обзор и миксы" : "Discover & mixes";
    if (view == "discover") {
        details = ru ? "В главном меню" : "Main menu";
        st = ru ? "Обзор и миксы" : "Discover & mixes";
    } else if (view == "mixes") {
        details = ru ? "Дропы и миксы" : "Drops & Mixes";
        st = ru ? "Персональные подборки" : "Personalized drops";
    } else if (view == "mixlab") {
        details = ru ? "Подбор микса" : "Mix Lab";
        st = !title.empty() ? title : (ru ? "Конструктор миксов" : "Custom mix builder");
    } else if (view == "wave") {
        details = ru ? "Моя волна" : "My Wave";
        st = ru ? "Бесконечный поток" : "Personalized radio stream";
    } else if (view == "stream") {
        details = ru ? "Просматривает ленту" : "Browsing Stream";
        st = ru ? "Подписки и репосты" : "Feed & reposts";
    } else if (view == "likes") {
        details = ru ? "Просматривает лайки" : "Browsing Likes";
        st = ru ? "Понравившиеся треки" : "Liked tracks";
    } else if (view == "library") {
        details = ru ? "В медиатеке" : "In Library";
        st = ru ? "Плейлисты и альбомы" : "Playlists & albums";
    } else if (view == "history") {
        details = ru ? "Просматривает историю" : "Viewing History";
        st = ru ? "Недавно прослушанное" : "Recently played tracks";
    } else if (view == "offline") {
        details = ru ? "Офлайн-библиотека" : "Offline library";
        st = ru ? "Сохранённые треки" : "Saved local tracks";
    } else if (view == "stats") {
        details = ru ? "Статистика прослушиваний" : "Listening stats";
        st = ru ? "Топ треков и артистов" : "Top tracks & artists";
    } else if (view == "search") {
        details = ru ? "Ищет музыку" : "Searching music";
        st = !query.empty() ? (std::string(ru ? "Запрос: " : "Query: ") + query) : (ru ? "Поиск в aswain" : "aswain Search");
    } else if (view == "playlist") {
        details = ru ? "Просматривает микс/плейлист" : "Viewing mix/playlist";
        st = !title.empty() ? title : (ru ? "Треклист" : "Tracklist");
    } else if (view == "artist") {
        details = ru ? "Профиль исполнителя" : "Viewing artist profile";
        st = !title.empty() ? title : "aswain";
    } else if (view == "settings") {
        details = ru ? "В настройках" : "In Settings";
        st = ru ? "Оформление, аккаунты и RPC" : "Appearance, accounts & RPC";
    } else if (view == "now") {
        details = ru ? "Экран трека" : "Now playing view";
        st = !title.empty() ? title : "aswain";
#ifdef SOUNDLINE_ENABLE_DJ_MIX
    } else if (view == "dj") {
        details = ru ? "Диджей микс" : "DJ Mix Studio";
        st = ru ? "Сведение двух дек" : "Live dual-deck mixing";
#endif
    }
    uiInNowView_.store(view == "now", std::memory_order_relaxed);
#ifdef SOUNDLINE_ENABLE_DJ_MIX
    uiInDjView_.store(view == "dj", std::memory_order_relaxed);
#endif

    const auto prog = audio_.progress();
    std::scoped_lock lock(activeTrackMutex_);
    uiViewId_ = view;
    uiViewDetails_ = std::move(details);
    uiViewState_ = std::move(st);
    pushDiscordPresenceLocked(activeTrack_, prog.state, prog.positionSec, prog.durationSec);
}

void AppController::handleSetAudioDsp(const nlohmann::json& payload) {
    {
        std::scoped_lock lock(settingsMutex_);
        if (payload.contains("boostPercent") && payload["boostPercent"].is_number_integer()) {
            settings_.boostPercent = std::clamp(payload["boostPercent"].get<int>(), 0, 600);
            audio_.setBoostPercent(settings_.boostPercent);
        }
        bool appliedNamedPreset = false;
        if (payload.contains("eqPreset") && payload["eqPreset"].is_string()) {
            const auto presetStr = payload["eqPreset"].get<std::string>();
            if (presetStr == "default" || presetStr == "voice" || presetStr == "bass" ||
                presetStr == "club" || presetStr == "custom") {
                settings_.eqPreset = presetStr;
                if (presetStr != "custom") {
                    audio_.setEqPreset(audio::eqPresetFromString(presetStr));
                    settings_.eqBandsDb = audio_.eqBandsDb();
                    appliedNamedPreset = true;
                }
            }
        }
        if (!appliedNamedPreset && payload.contains("eqBands") && payload["eqBands"].is_array()) {
            const auto& arr = payload["eqBands"];
            for (size_t i = 0; i < settings_.eqBandsDb.size() && i < arr.size(); ++i) {
                if (arr[i].is_number()) {
                    const float val = arr[i].get<float>();
                    settings_.eqBandsDb[i] = std::isfinite(val) ? std::clamp(val, -12.0f, 12.0f) : 0.0f;
                }
            }
            settings_.eqPreset = "custom";
            audio_.setEqBandsDb(settings_.eqBandsDb, true);
        } else if (settings_.eqPreset == "custom" && payload.contains("eqPreset")) {
            audio_.setEqBandsDb(settings_.eqBandsDb, true);
        }
        if (payload.contains("playbackSpeed") && payload["playbackSpeed"].is_number()) {
            const float sp = payload["playbackSpeed"].get<float>();
            if (std::isfinite(sp)) {
                settings_.playbackSpeed = std::clamp(sp, 0.50f, 1.50f);
                audio_.setPlaybackSpeed(settings_.playbackSpeed);
            }
        }
        if (payload.contains("preservePitch") && payload["preservePitch"].is_boolean()) {
            settings_.preservePitch = payload["preservePitch"].get<bool>();
            audio_.setPreservePitch(settings_.preservePitch);
        }
        if (payload.contains("reverbPercent") && payload["reverbPercent"].is_number_integer()) {
            settings_.reverbPercent = std::clamp(payload["reverbPercent"].get<int>(), 0, 100);
            audio_.setReverbPercent(settings_.reverbPercent);
        }
        if (payload.contains("normalizeVolume") && payload["normalizeVolume"].is_boolean()) {
            settings_.normalizeVolume = payload["normalizeVolume"].get<bool>();
            audio_.setNormalizeVolume(settings_.normalizeVolume);
        }
        if (payload.contains("crossfadeSeconds") && payload["crossfadeSeconds"].is_number_integer()) {
            settings_.crossfadeSeconds = std::clamp(payload["crossfadeSeconds"].get<int>(), 0, 8);
            audio_.setCrossfadeSeconds(settings_.crossfadeSeconds);
        }
        settingsStore_.save(settings_);
    }
    const auto s = settings();
    emit("dspUpdated", {
        {"boostPercent", s.boostPercent},
        {"eqPreset", s.eqPreset},
        {"eqBands", s.eqBandsDb},
        {"playbackSpeed", s.playbackSpeed},
        {"preservePitch", s.preservePitch},
        {"reverbPercent", s.reverbPercent},
        {"normalizeVolume", s.normalizeVolume},
        {"crossfadeSeconds", s.crossfadeSeconds},
    });
}

void AppController::handleUpdateSettings(const nlohmann::json& payload) {
    bool deviceChanged = false;
    bool networkChanged = false;
    std::string newDeviceId;
    {
        std::scoped_lock lock(settingsMutex_);
        if (payload.contains("language") && payload["language"].is_string()) {
            const auto lang = payload["language"].get<std::string>();
            if (lang == "ru" || lang == "en") {
                settings_.language = lang;
            }
        }
        if (payload.contains("audioDeviceId") && payload["audioDeviceId"].is_string()) {
            newDeviceId = payload["audioDeviceId"].get<std::string>();
            if (newDeviceId != settings_.audioDeviceId) {
                settings_.audioDeviceId = newDeviceId;
                deviceChanged = true;
            }
        }
        if (payload.contains("cacheMaxMb") && payload["cacheMaxMb"].is_number_integer()) {
            settings_.cacheMaxMb = std::clamp(payload["cacheMaxMb"].get<int>(), 16, 2048);
            cache_.setMaxBytes(static_cast<uint64_t>(settings_.cacheMaxMb) * 1024ULL * 1024ULL);
        }
        if (payload.contains("globalMediaKeys") && payload["globalMediaKeys"].is_boolean()) {
            settings_.globalMediaKeys = payload["globalMediaKeys"].get<bool>();
        }
        bool customHkChanged = false;
        if (payload.contains("minimizeToTray") && payload["minimizeToTray"].is_boolean()) {
            settings_.minimizeToTray = payload["minimizeToTray"].get<bool>();
        }
        if (payload.contains("customHotkeysEnabled") && payload["customHotkeysEnabled"].is_boolean()) {
            settings_.customHotkeysEnabled = payload["customHotkeysEnabled"].get<bool>();
            customHkChanged = true;
        }
        auto updateHkField = [&](const char* key, std::string& field) {
            if (payload.contains(key) && payload[key].is_string()) {
                const auto val = payload[key].get<std::string>();
                if (val != field) {
                    field = val;
                    customHkChanged = true;
                }
            }
        };
        updateHkField("hkPlayPause", settings_.hkPlayPause);
        updateHkField("hkNext", settings_.hkNext);
        updateHkField("hkPrev", settings_.hkPrev);
        updateHkField("hkLike", settings_.hkLike);
        updateHkField("hkMiniMode", settings_.hkMiniMode);
        if (payload.contains("discordRpc") && payload["discordRpc"].is_boolean()) {
            settings_.discordRpc = payload["discordRpc"].get<bool>();
            discord_.setEnabled(settings_.discordRpc);
        }
        if (payload.contains("accentColor") && payload["accentColor"].is_string()) {
            const auto hex = payload["accentColor"].get<std::string>();
            if (hex.size() == 7 && hex[0] == '#' &&
                std::all_of(hex.begin() + 1, hex.end(), [](unsigned char c) { return std::isxdigit(c) != 0; })) {
                settings_.accentColor = hex;
            }
        }
        if (payload.contains("themeSurface") && payload["themeSurface"].is_string()) {
            const auto surf = payload["themeSurface"].get<std::string>();
            if (surf == "espresso" || surf == "graphite" || surf == "rose" || surf == "oled") {
                settings_.themeSurface = surf;
            }
        }
        if (payload.contains("discordClientId") && payload["discordClientId"].is_string()) {
            const auto cid = payload["discordClientId"].get<std::string>();
            if (!cid.empty()) {
                settings_.discordClientId = cid;
                discord_.setClientId(cid);
            }
        }
        if (payload.contains("networkMode") && payload["networkMode"].is_string()) {
            const auto nm = payload["networkMode"].get<std::string>();
            if (nm == "auto" || nm == "bypass" || nm == "direct" || nm == "custom") {
                if (nm != settings_.networkMode) {
                    settings_.networkMode = nm;
                    networkChanged = true;
                }
            }
        }
        if (payload.contains("customProxy") && payload["customProxy"].is_string()) {
            const auto cp = payload["customProxy"].get<std::string>();
            if (cp != settings_.customProxy) {
                settings_.customProxy = cp;
                networkChanged = true;
            }
        }
        settingsStore_.save(settings_);
    }

    if (deviceChanged) {
        audio_.setOutputDevice(newDeviceId);
    }

    const auto s = settings();
    if (networkChanged) {
        bypassProxy_.configure(soundcloud::networkModeFromString(s.networkMode), s.customProxy);
        postTask([this]() { (void)bypassProxy_.runConnectivityCheck(); });
    }
    {
        MediaKeysToggleFn toggleFn;
        CustomHotkeysFn hkFn;
        {
            std::scoped_lock lock(cbMutex_);
            toggleFn = mediaKeysToggle_;
            hkFn = customHotkeys_;
        }
        if (toggleFn) toggleFn(s.globalMediaKeys);
        if (hkFn) {
            hkFn(platform::CustomHotkeyBindings{
                s.customHotkeysEnabled, s.hkPlayPause, s.hkNext, s.hkPrev, s.hkLike, s.hkMiniMode
            });
        }
    }
    emit("settingsUpdated", {
        {"volume", s.volume},
        {"muted", s.muted},
        {"boostPercent", s.boostPercent},
        {"eqPreset", s.eqPreset},
        {"eqBands", s.eqBandsDb},
        {"playbackSpeed", s.playbackSpeed},
        {"preservePitch", s.preservePitch},
        {"reverbPercent", s.reverbPercent},
        {"normalizeVolume", s.normalizeVolume},
        {"crossfadeSeconds", s.crossfadeSeconds},
        {"audioDeviceId", s.audioDeviceId},
        {"language", s.language},
        {"accentColor", s.accentColor},
        {"themeSurface", s.themeSurface},
        {"cacheMaxMb", s.cacheMaxMb},
        {"globalMediaKeys", s.globalMediaKeys},
        {"minimizeToTray", s.minimizeToTray},
        {"customHotkeysEnabled", s.customHotkeysEnabled},
        {"hkPlayPause", s.hkPlayPause},
        {"hkNext", s.hkNext},
        {"hkPrev", s.hkPrev},
        {"hkLike", s.hkLike},
        {"hkMiniMode", s.hkMiniMode},
        {"discordRpc", s.discordRpc},
        {"discordClientId", s.discordClientId},
        {"networkMode", s.networkMode},
        {"customProxy", s.customProxy},
    });
    if (s.discordRpc) {
        const auto prog = audio_.progress();
        std::scoped_lock lock(activeTrackMutex_);
        pushDiscordPresenceLocked(activeTrack_, prog.state, prog.positionSec, prog.durationSec);
    }
}

void AppController::persistQueueState() {
    const auto snap = queue_.snapshot();
    const auto prog = audio_.progress();
    PlaybackContext ctxCopy;
    {
        std::scoped_lock lock(activeTrackMutex_);
        ctxCopy = activeContext_;
    }
    soundcloud::PersistedQueueData pq;
    pq.tracks = snap.tracks;
    pq.currentIndex = snap.currentIndex;
    pq.shuffle = snap.shuffle;
    pq.repeat = snap.repeat;
    pq.positionSec = prog.positionSec;
    pq.contextKind = ctxCopy.kind;
    pq.contextId = ctxCopy.id;
    pq.contextUrn = ctxCopy.urn;
    pq.contextTitle = ctxCopy.title;
    pq.contextPermalinkUrl = ctxCopy.permalinkUrl;
    sessionStore_.saveQueue(pq);
}

void AppController::playCurrentInQueue() {
    if (auto current = queue_.current()) {
        playTrackObject(*current, false);
    }
}

void AppController::playTrackObject(const core::Track& track, bool preferCrossfade) {
    const uint64_t gen = playGeneration_.fetch_add(1) + 1;
    {
        std::scoped_lock transLock(playbackTransitionMutex_);
        if (!preferCrossfade) {
            streamCancelFlag_.store(true);
            audio_.stop();
            streamCancelFlag_.store(false);
        }
    }

    PlaybackContext ctxCopy;
    double initialPosSec = 0.0;
    {
        std::scoped_lock lock(activeTrackMutex_);
        if (!preferCrossfade) {
            activeTrack_ = track;
            lastExtState_ = audio::PlaybackState::Buffering;
            lastExtTrackId_ = track.id;
            if (pendingRestoreTrackId_ == track.id && pendingRestorePosSec_ > 0.5) {
                initialPosSec = pendingRestorePosSec_;
            }
        }
        ctxCopy = activeContext_;
    }

    SmtcTrackFn smtcFn;
    {
        std::scoped_lock lock(cbMutex_);
        smtcFn = smtcTrack_;
    }
    if (!preferCrossfade) {
        if (smtcFn) {
            smtcFn(SmtcTrackInfo{track.title, track.artistName, track.artworkUrl});
        }
        emit("nowPlaying", {
            {"track", core::trackToJson(track)},
            {"isSnipped", track.isSnipped},
            {"codecLabel", ""},
            {"context", contextToJson(ctxCopy)},
        });
        emit("playbackProgress", {
            {"state", "buffering"},
            {"positionSec", initialPosSec},
            {"durationSec", static_cast<double>(track.durationMs) / 1000.0},
            {"bufferedSec", 0.0},
            {"errorMessage", ""},
        });
    }

    core::Track fullTrack = track;
    bool fetchedFresh = false;
    if (fullTrack.transcodings.empty()) {
        if (auto cached = scClient_.getCachedTrack(fullTrack.id)) {
            cached->liked = fullTrack.liked || cached->liked;
            cached->reposted = fullTrack.reposted || cached->reposted;
            fullTrack = std::move(*cached);
        } else if (auto parsed = scClient_.fetchTrackDetail(fullTrack.id, &streamCancelFlag_)) {
            parsed->liked = fullTrack.liked || parsed->liked;
            parsed->reposted = fullTrack.reposted || parsed->reposted;
            fullTrack = std::move(*parsed);
            fetchedFresh = true;
        }
    }

    if (playGeneration_.load() != gen || shuttingDown_.load()) {
        return;
    }

    auto resolved = scClient_.resolveStream(fullTrack, &streamCancelFlag_);
    if ((!resolved.error.empty() || resolved.url.empty()) &&
        resolved.error != "Cancelled" &&
        !fetchedFresh &&
        fullTrack.id > 0 &&
        playGeneration_.load() == gen &&
        !shuttingDown_.load()) {
        // Cached or playlist transcodings / track_authorization can go stale; re-hydrate track once
        if (auto fresh = scClient_.fetchTrackDetail(fullTrack.id, &streamCancelFlag_)) {
            fresh->liked = fullTrack.liked || fresh->liked;
            fresh->reposted = fullTrack.reposted || fresh->reposted;
            fullTrack = std::move(*fresh);
            resolved = scClient_.resolveStream(fullTrack, &streamCancelFlag_);
        }
    }
    if (playGeneration_.load() != gen || shuttingDown_.load()) {
        return;
    }
    if (!resolved.error.empty() || resolved.url.empty()) {
        if (preferCrossfade) {
            audio_.stop();
        }
        if (resolved.error != "Cancelled" &&
            queue_.remainingCount() > 0 &&
            consecutiveTrackErrors_.fetch_add(1) < 3) {
            const std::string skipNote = resolved.error;
            postTask([this, skipNote]() {
                if (shuttingDown_.load()) return;
                if (auto next = queue_.next(false)) {
                    emitToast("info",
                        settings().language == "ru"
                            ? "Трек недоступен — включаем следующий"
                            : ("Track unavailable, skipping next (" + skipNote + ")"));
                    playTrackObject(*next);
                    emitQueueState();
                    postTask([this]() { maybeRefillWaveQueue(); });
                }
            });
            return;
        }
        emitToast("error", resolved.error.empty() ? "Track stream unavailable" : resolved.error);
        emit("playbackProgress", {
            {"state", "error"},
            {"positionSec", 0.0},
            {"durationSec", static_cast<double>(fullTrack.durationMs) / 1000.0},
            {"bufferedSec", 0.0},
            {"errorMessage", resolved.error},
        });
        {
            std::scoped_lock lock(activeTrackMutex_);
            activeTrack_.reset();
            lastExtState_ = audio::PlaybackState::Error;
            pushDiscordPresenceLocked(std::nullopt, audio::PlaybackState::Error, 0.0, 0.0);
        }
        return;
    }

    if (!fullTrack.waveformUrl.empty()) {
        const std::string wfUrl = fullTrack.waveformUrl;
        const int64_t wfTrackId = fullTrack.id;
        postTask([this, wfUrl, wfTrackId, gen]() {
            if (playGeneration_.load() != gen) return;
            const auto wf = scClient_.fetchWaveform(wfUrl, &streamCancelFlag_);
            if (playGeneration_.load() != gen || wf.samples.empty()) return;
            emit("waveformLoaded", {
                {"trackId", wfTrackId},
                {"samples", wf.samples},
            });
        });
    }

    const double durSec = static_cast<double>(fullTrack.durationMs) / 1000.0;
    double resumeSeekSec = 0.0;
    {
        std::scoped_lock transLock(playbackTransitionMutex_);
        if (playGeneration_.load() != gen || shuttingDown_.load()) {
            return;
        }
        {
            std::scoped_lock lock(activeTrackMutex_);
            activeTrack_ = fullTrack;
            if (preferCrossfade) {
                lastExtState_ = audio::PlaybackState::Playing;
                lastExtTrackId_ = fullTrack.id;
            }
            if (!preferCrossfade && pendingRestoreTrackId_ == fullTrack.id && pendingRestorePosSec_ > 0.5) {
                resumeSeekSec = pendingRestorePosSec_;
            }
            pendingRestoreTrackId_ = 0;
            pendingRestorePosSec_ = 0.0;
        }
        if (smtcFn) {
            smtcFn(SmtcTrackInfo{fullTrack.title, fullTrack.artistName, fullTrack.artworkUrl});
        }
        emit("nowPlaying", {
            {"track", core::trackToJson(fullTrack)},
            {"isSnipped", resolved.isSnipped},
            {"codecLabel", formatCodecLabel(resolved)},
            {"context", contextToJson(ctxCopy)},
        });

        auto refreshCb = [this, fullTrack]() {
            if (fullTrack.id > 0) {
                if (auto fresh = scClient_.fetchTrackDetail(fullTrack.id, &streamCancelFlag_)) {
                    return scClient_.resolveStream(*fresh, &streamCancelFlag_);
                }
            }
            return scClient_.resolveStream(fullTrack, &streamCancelFlag_);
        };
        if (preferCrossfade) {
            audio_.crossfadeTo(resolved, durSec, std::move(refreshCb));
        } else {
            audio_.play(resolved, durSec, std::move(refreshCb));
            if (resumeSeekSec > 0.5 && (durSec <= 0.0 || resumeSeekSec < durSec - 1.0)) {
                audio_.seek(resumeSeekSec);
            }
        }
    }
    consecutiveTrackErrors_.store(0, std::memory_order_relaxed);
    {
        const auto pNow = audio_.progress();
        emit("playbackProgress", {
            {"state", playbackStateToString(pNow.state == audio::PlaybackState::Idle ? audio::PlaybackState::Buffering : pNow.state)},
            {"positionSec", pNow.positionSec},
            {"durationSec", pNow.durationSec > 0.0 ? pNow.durationSec : durSec},
            {"bufferedSec", pNow.bufferedSec},
            {"errorMessage", pNow.errorMessage},
        });
    }

    scClient_.recordPlay(fullTrack, ctxCopy.urn);
    persistQueueState();
    persistPlaybackState();
    if (!ctxCopy.urn.empty()) {
        handleRecentMixes();
    }
}

void AppController::emitQueueState() {
    const auto snap = queue_.snapshot();
    nlohmann::json tracks = nlohmann::json::array();
    for (const auto& t : snap.tracks) {
        tracks.push_back(core::trackToJson(t));
    }
    PlaybackContext ctxCopy;
    {
        std::scoped_lock lock(activeTrackMutex_);
        ctxCopy = activeContext_;
    }
    emit("queueUpdated", {
        {"tracks", std::move(tracks)},
        {"currentIndex", snap.currentIndex},
        {"shuffle", snap.shuffle},
        {"repeat", repeatModeToString(snap.repeat)},
        {"context", contextToJson(ctxCopy)},
    });
}

#ifdef SOUNDLINE_ENABLE_DJ_MIX
namespace {

double parseBpmNumber(std::string_view text, size_t startPos) {
    size_t i = startPos;
    double val = 0.0;
    int intDigits = 0;
    while (i < text.size() && std::isdigit(static_cast<unsigned char>(text[i]))) {
        val = val * 10.0 + static_cast<double>(text[i] - '0');
        ++intDigits;
        ++i;
        if (intDigits > 3) return 0.0;
    }
    if (intDigits < 2) return 0.0;
    if (i + 1 < text.size() && text[i] == '.' && std::isdigit(static_cast<unsigned char>(text[i + 1]))) {
        val += static_cast<double>(text[i + 1] - '0') * 0.1;
    }
    return (val >= 65.0 && val <= 185.0) ? val : 0.0;
}

double extractExplicitBpm(const core::Track& tr) {
    const std::string combined = tr.tagList + " " + tr.genre + " " + tr.title + " " + tr.description;
    std::string lower;
    lower.reserve(combined.size());
    for (unsigned char ch : combined) {
        lower.push_back(static_cast<char>(std::tolower(ch)));
    }
    size_t pos = 0;
    while ((pos = lower.find("bpm", pos)) != std::string::npos) {
        // Check right after "bpm" (e.g. "bpm 128", "bpm:130")
        size_t p = pos + 3;
        while (p < lower.size() && (lower[p] == ' ' || lower[p] == ':' || lower[p] == '=' || lower[p] == '-')) {
            ++p;
        }
        if (p < lower.size() && std::isdigit(static_cast<unsigned char>(lower[p]))) {
            const double candidate = parseBpmNumber(lower, p);
            if (candidate > 0.0) return candidate;
        }
        // Check immediately before "bpm" (e.g. "128 bpm", "140bpm")
        if (pos > 0) {
            size_t b = pos;
            while (b > 0 && (lower[b - 1] == ' ' || lower[b - 1] == '-' || lower[b - 1] == '_')) {
                --b;
            }
            size_t endNum = b;
            while (b > 0 && (std::isdigit(static_cast<unsigned char>(lower[b - 1])) || lower[b - 1] == '.')) {
                --b;
            }
            if (b < endNum && std::isdigit(static_cast<unsigned char>(lower[b]))) {
                const double candidate = parseBpmNumber(lower, b);
                if (candidate > 0.0) return candidate;
            }
        }
        pos += 3;
    }
    return 0.0;
}

double estimateWaveformBpm(const std::vector<float>& samples, double durationSec) {
    if (samples.size() < 120 || durationSec < 18.0) return 0.0;
    const double fs = static_cast<double>(samples.size()) / durationSec;
    if (fs < 4.5 || fs > 60.0) return 0.0;

    const size_t n = samples.size();
    std::vector<double> flux(n, 0.0);
    for (size_t i = 1; i < n; ++i) {
        flux[i] = std::max(0.0, static_cast<double>(samples[i]) - static_cast<double>(samples[i - 1]));
    }
    const int halfWin = std::max(3, static_cast<int>(std::round(fs * 1.1)));
    std::vector<double> onset(n, 0.0);
    for (size_t i = 0; i < n; ++i) {
        const size_t lo = (i > static_cast<size_t>(halfWin)) ? (i - static_cast<size_t>(halfWin)) : 0;
        const size_t hi = std::min(n - 1, i + static_cast<size_t>(halfWin));
        double sum = 0.0;
        for (size_t j = lo; j <= hi; ++j) sum += flux[j];
        const double mean = sum / static_cast<double>(hi - lo + 1);
        onset[i] = std::max(0.0, flux[i] - mean * 1.05);
    }

    const size_t iStart = n / 6;
    const size_t iEnd = (n * 5) / 6;
    if (iEnd <= iStart + 20) return 0.0;

    auto sampleOnset = [&](double idx) -> double {
        if (idx < 0.0 || idx >= static_cast<double>(n - 1)) return 0.0;
        const size_t k = static_cast<size_t>(idx);
        const double frac = idx - static_cast<double>(k);
        return onset[k] * (1.0 - frac) + onset[k + 1] * frac;
    };

    double bestBpm = 0.0;
    double bestScore = 0.0;
    const double maxBpm = std::min(168.0, fs * 28.0);
    for (double bpm = 74.0; bpm <= maxBpm; bpm += 0.5) {
        const double beatFrames = (60.0 / bpm) * fs;
        if (beatFrames < 1.8) continue;
        double corr = 0.0;
        double energy = 0.0;
        for (size_t i = iStart; i < iEnd; ++i) {
            const double cur = onset[i];
            if (cur <= 1e-6) continue;
            energy += cur;
            const double s1 = sampleOnset(static_cast<double>(i) + beatFrames);
            const double s2 = sampleOnset(static_cast<double>(i) + beatFrames * 2.0);
            const double s4 = sampleOnset(static_cast<double>(i) + beatFrames * 4.0);
            corr += cur * (0.50 * s1 + 0.30 * s2 + 0.20 * s4);
        }
        if (energy <= 1e-6) continue;
        // Mild Gaussian tempo preference centered around 124 BPM avoids half/double ambiguity
        const double diff = (bpm - 124.0) / 34.0;
        const double prior = 0.86 + 0.14 * std::exp(-0.5 * diff * diff);
        const double score = (corr / energy) * prior;
        if (score > bestScore) {
            bestScore = score;
            bestBpm = bpm;
        }
    }
    if (bestBpm <= 0.0 || bestScore < 0.004) return 0.0;
    const double roundedInt = std::round(bestBpm);
    return (std::abs(bestBpm - roundedInt) < 0.16) ? roundedInt : std::round(bestBpm * 10.0) / 10.0;
}

double fallbackBpmForGenre(const core::Track& tr) {
    std::string text;
    text.reserve(tr.genre.size() + tr.tagList.size() + tr.title.size() + 4);
    auto appendLower = [&](std::string_view sv) {
        for (unsigned char ch : sv) text.push_back(static_cast<char>(std::tolower(ch)));
        text.push_back(' ');
    };
    appendLower(tr.genre);
    appendLower(tr.tagList);
    appendLower(tr.title);
    if (text.find("dnb") != std::string::npos || text.find("drum and bass") != std::string::npos || text.find("jungle") != std::string::npos) return 174.0;
    if (text.find("hardstyle") != std::string::npos) return 150.0;
    if (text.find("dubstep") != std::string::npos || text.find("riddim") != std::string::npos) return 140.0;
    if (text.find("phonk") != std::string::npos || text.find("drift") != std::string::npos) return 134.0;
    if (text.find("trap") != std::string::npos || text.find("drill") != std::string::npos || text.find("rage") != std::string::npos) return 138.0;
    if (text.find("house") != std::string::npos || text.find("techno") != std::string::npos || text.find("trance") != std::string::npos || text.find("club") != std::string::npos) return 126.0;
    if (text.find("hip-hop") != std::string::npos || text.find("hip hop") != std::string::npos || text.find("rap") != std::string::npos || text.find("plugg") != std::string::npos) return 130.0;
    if (text.find("synthwave") != std::string::npos || text.find("retrowave") != std::string::npos) return 114.0;
    return 122.0;
}

core::Track trackFromUiJson(const nlohmann::json& item) {
    core::Track t;
    t.id = item.value("id", int64_t{0});
    t.urn = item.value("urn", "");
    t.title = item.value("title", "");
    t.artistName = item.value("artistName", "");
    t.artistId = item.value("artistId", int64_t{0});
    t.genre = item.value("genre", "");
    t.description = item.value("description", "");
    t.tagList = item.value("tagList", "");
    t.artworkUrl = item.value("artworkUrl", "");
    t.waveformUrl = item.value("waveformUrl", "");
    t.permalinkUrl = item.value("permalinkUrl", "");
    t.durationMs = item.value("durationMs", int64_t{0});
    t.fullDurationMs = item.value("fullDurationMs", t.durationMs);
    t.policy = item.value("policy", "");
    t.liked = item.value("liked", false);
    t.reposted = item.value("reposted", false);
    t.offlineCached = item.value("offlineCached", false);
    t.isSnipped = item.value("isSnipped", false);
    return t;
}

std::vector<float> downsampleWaveformForUi(const std::vector<float>& raw, size_t targetBars) {
    if (raw.size() <= targetBars || targetBars == 0) return raw;
    std::vector<float> out(targetBars, 0.1f);
    const double step = static_cast<double>(raw.size()) / static_cast<double>(targetBars);
    for (size_t i = 0; i < targetBars; ++i) {
        const size_t lo = static_cast<size_t>(std::floor(static_cast<double>(i) * step));
        const size_t hi = std::min(raw.size(), std::max(lo + 1, static_cast<size_t>(std::floor(static_cast<double>(i + 1) * step))));
        float mx = 0.0f;
        for (size_t j = lo; j < hi; ++j) mx = std::max(mx, raw[j]);
        out[i] = mx;
    }
    return out;
}

}  // namespace

void AppController::handleDjLoadDeck(int deckIdx, const nlohmann::json& trackObj, int64_t trackId, bool autoPlay) {
    if (deckIdx != 0 && deckIdx != 1) return;
    const uint64_t gen = djLoadGen_[deckIdx].fetch_add(1) + 1;
    core::Track seedTrack;
    if (!trackObj.empty() && trackObj.is_object()) {
        seedTrack = trackFromUiJson(trackObj);
    }
    if (seedTrack.id <= 0 && trackId > 0) {
        seedTrack.id = trackId;
    }
    if (seedTrack.id <= 0) return;

    emit("djDeckLoading", {
        {"deck", deckIdx},
        {"trackId", seedTrack.id},
        {"track", core::trackToJson(seedTrack)},
    });

    postTask([this, deckIdx, seedTrack, gen, autoPlay]() {
        if (djLoadGen_[deckIdx].load() != gen || shuttingDown_.load()) return;

        if (!audio_.isDjMode()) {
            audio_.setDjMode(true);
        } else {
            audio_.djSetDeckPlaying(deckIdx, false);
        }

        core::Track fullTrack = seedTrack;
        bool fetchedFresh = false;
        if (fullTrack.transcodings.empty() && fullTrack.id > 0) {
            if (auto cached = scClient_.getCachedTrack(fullTrack.id)) {
                cached->liked = fullTrack.liked || cached->liked;
                cached->reposted = fullTrack.reposted || cached->reposted;
                fullTrack = std::move(*cached);
            } else if (auto parsed = scClient_.fetchTrackDetail(fullTrack.id, nullptr)) {
                parsed->liked = fullTrack.liked || parsed->liked;
                parsed->reposted = fullTrack.reposted || parsed->reposted;
                fullTrack = std::move(*parsed);
                fetchedFresh = true;
            }
        }
        if (djLoadGen_[deckIdx].load() != gen || shuttingDown_.load()) return;

        auto resolved = scClient_.resolveStream(fullTrack, nullptr, true);
        if ((!resolved.error.empty() || resolved.url.empty()) &&
            !fetchedFresh &&
            fullTrack.id > 0 &&
            djLoadGen_[deckIdx].load() == gen &&
            !shuttingDown_.load()) {
            if (auto fresh = scClient_.fetchTrackDetail(fullTrack.id, nullptr)) {
                fresh->liked = fullTrack.liked || fresh->liked;
                fresh->reposted = fullTrack.reposted || fresh->reposted;
                fullTrack = std::move(*fresh);
                resolved = scClient_.resolveStream(fullTrack, nullptr, true);
            }
        }
        if (djLoadGen_[deckIdx].load() != gen || shuttingDown_.load()) return;

        if (!resolved.error.empty() || resolved.url.empty()) {
            emit("djDeckError", {
                {"deck", deckIdx},
                {"trackId", fullTrack.id},
                {"error", resolved.error.empty() ? "Track stream unavailable" : resolved.error},
            });
            return;
        }

        core::WaveformData wf;
        if (!fullTrack.waveformUrl.empty()) {
            wf = scClient_.fetchWaveform(fullTrack.waveformUrl, nullptr, 1800);
        }
        if (djLoadGen_[deckIdx].load() != gen || shuttingDown_.load()) return;

        const double durSec = static_cast<double>(fullTrack.durationMs) / 1000.0;
        std::string bpmSource = "meta";
        double bpm = extractExplicitBpm(fullTrack);
        if (bpm <= 0.0) {
            bpm = estimateWaveformBpm(wf.samples, durSec);
            if (bpm > 0.0) {
                bpmSource = "wave";
            } else {
                bpm = fallbackBpmForGenre(fullTrack);
                bpmSource = "est";
            }
        }

        auto refreshCb = [this, fullTrack]() {
            if (fullTrack.id > 0) {
                if (auto fresh = scClient_.fetchTrackDetail(fullTrack.id, nullptr)) {
                    return scClient_.resolveStream(*fresh, nullptr, true);
                }
            }
            return scClient_.resolveStream(fullTrack, nullptr, true);
        };

        audio_.djLoadDeck(deckIdx, resolved, durSec, std::move(refreshCb), autoPlay);

        emit("djDeckReady", {
            {"deck", deckIdx},
            {"track", core::trackToJson(fullTrack)},
            {"codecLabel", formatCodecLabel(resolved)},
            {"bpm", bpm},
            {"bpmSource", bpmSource},
            {"waveform", downsampleWaveformForUi(wf.samples, 260)},
            {"durationSec", durSec},
            {"isSnipped", resolved.isSnipped},
        });
    });
}
#endif

}  // namespace our::ui
