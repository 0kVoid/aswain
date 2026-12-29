#include "soundcloud/SessionStore.hpp"

#include "core/JsonModels.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <fstream>
#include <system_error>

namespace our::soundcloud {

namespace {

bool atomicWriteJson(const std::filesystem::path& filePath, const nlohmann::json& j) {
    if (filePath.empty()) {
        return false;
    }
    std::error_code ec;
    std::filesystem::create_directories(filePath.parent_path(), ec);
    std::filesystem::path tmp = filePath;
    tmp += L".tmp";
    {
        std::ofstream ofs(tmp, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            return false;
        }
        ofs << core::safeJsonDump(j, 2);
        if (!ofs.good()) {
            return false;
        }
    }
    std::filesystem::rename(tmp, filePath, ec);
    if (ec) {
        std::filesystem::remove(filePath, ec);
        ec.clear();
        std::filesystem::rename(tmp, filePath, ec);
    }
    return !ec;
}

int64_t nowEpochSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

nlohmann::json trackToStoredJson(const core::Track& track) {
    nlohmann::json j{
        {"id", track.id},
        {"urn", track.urn},
        {"title", track.title},
        {"genre", track.genre},
        {"artwork_url", track.artworkUrl},
        {"waveform_url", track.waveformUrl},
        {"permalink_url", track.permalinkUrl},
        {"duration", track.durationMs},
        {"full_duration", track.fullDurationMs},
        {"playback_count", track.playbackCount},
        {"likes_count", track.likesCount},
        {"reposts_count", track.repostsCount},
        {"comment_count", track.commentCount},
        {"policy", track.policy},
        {"track_authorization", track.trackAuthorization},
        {"liked", track.liked},
        {"reposted", track.reposted},
        {"offlineCached", track.offlineCached},
        {"user", {
            {"id", track.artistId},
            {"username", track.artistName},
            {"avatar_url", track.artistAvatarUrl}
        }},
    };
    nlohmann::json tcArr = nlohmann::json::array();
    for (const auto& tc : track.transcodings) {
        tcArr.push_back({
            {"url", tc.url},
            {"preset", tc.preset},
            {"quality", tc.quality},
            {"snipped", tc.snipped},
            {"format", {{"protocol", tc.protocol}, {"mime_type", tc.mimeType}}}
        });
    }
    j["media"] = {{"transcodings", std::move(tcArr)}};
    return j;
}

}  // namespace

SessionStore::SessionStore(
    std::filesystem::path sessionFile,
    std::filesystem::path historyFile,
    std::filesystem::path recentMixesFile,
    std::filesystem::path queueFile,
    std::filesystem::path statsFile,
    std::filesystem::path offlineIndexFile,
    std::filesystem::path wavePrefsFile,
    std::filesystem::path playbackStateFile,
    std::filesystem::path customMixesFile,
    std::filesystem::path accountsFile)
    : sessionFile_(std::move(sessionFile)),
      historyFile_(std::move(historyFile)),
      recentMixesFile_(std::move(recentMixesFile)),
      queueFile_(std::move(queueFile)),
      statsFile_(std::move(statsFile)),
      offlineIndexFile_(std::move(offlineIndexFile)),
      wavePrefsFile_(std::move(wavePrefsFile)),
      playbackStateFile_(std::move(playbackStateFile)),
      customMixesFile_(std::move(customMixesFile)),
      accountsFile_(std::move(accountsFile)) {}

SessionData SessionStore::loadSession() const {
    std::scoped_lock lock(mutex_);
    SessionData data;
    std::ifstream ifs(sessionFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return data;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (j.is_object()) {
            if (j.contains("oauthToken") && j["oauthToken"].is_string()) {
                data.oauthToken = j["oauthToken"].get<std::string>();
            }
            if (j.contains("clientId") && j["clientId"].is_string()) {
                data.clientId = j["clientId"].get<std::string>();
            }
            if (j.contains("refreshToken") && j["refreshToken"].is_string()) {
                data.refreshToken = j["refreshToken"].get<std::string>();
            }
        }
    } catch (...) {
        return {};
    }
    return data;
}

bool SessionStore::saveSession(const SessionData& session) const {
    std::scoped_lock lock(mutex_);
    return atomicWriteJson(sessionFile_, nlohmann::json{
        {"oauthToken", session.oauthToken},
        {"clientId", session.clientId},
        {"refreshToken", session.refreshToken},
    });
}

void SessionStore::clearSession() const {
    std::scoped_lock lock(mutex_);
    auto data = SessionData{};
    if (std::filesystem::exists(sessionFile_)) {
        std::ifstream ifs(sessionFile_, std::ios::binary);
        try {
            nlohmann::json j;
            ifs >> j;
            if (j.is_object() && j.contains("clientId") && j["clientId"].is_string()) {
                data.clientId = j["clientId"].get<std::string>();
            }
        } catch (...) {
        }
    }
    nlohmann::json j{
        {"oauthToken", ""},
        {"clientId", data.clientId},
        {"refreshToken", ""},
    };
    std::ofstream ofs(sessionFile_, std::ios::binary | std::ios::trunc);
    if (ofs.is_open()) {
        ofs << core::safeJsonDump(j, 2);
    }
}

std::vector<core::Track> SessionStore::loadLocalHistory() const {
    std::scoped_lock lock(mutex_);
    std::vector<core::Track> tracks;
    std::ifstream ifs(historyFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return tracks;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (j.is_array()) {
            for (const auto& item : j) {
                core::Track t = core::parseTrackJson(item);
                if (t.id > 0 && !t.title.empty()) {
                    tracks.push_back(std::move(t));
                }
            }
        }
    } catch (...) {
        return {};
    }
    return tracks;
}

void SessionStore::recordLocalPlay(const core::Track& track) {
    if (track.id <= 0 || track.title.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    std::vector<nlohmann::json> entries;
    if (std::filesystem::exists(historyFile_)) {
        std::ifstream ifs(historyFile_, std::ios::binary);
        try {
            nlohmann::json existing;
            ifs >> existing;
            if (existing.is_array()) {
                for (const auto& item : existing) {
                    if (item.is_object() && item.value("id", int64_t{0}) != track.id) {
                        entries.push_back(item);
                    }
                }
            }
        } catch (...) {
        }
    }
    entries.insert(entries.begin(), core::trackToStorageJson(track));
    if (entries.size() > 60) {
        entries.resize(60);
    }
    (void)atomicWriteJson(historyFile_, nlohmann::json(entries));
}

std::vector<core::Playlist> SessionStore::loadLocalMixes() const {
    std::scoped_lock lock(mutex_);
    std::vector<core::Playlist> mixes;
    if (recentMixesFile_.empty()) {
        return mixes;
    }
    std::ifstream ifs(recentMixesFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return mixes;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (j.is_array()) {
            for (const auto& item : j) {
                core::Playlist pl = core::parsePlaylistJson(item);
                if (pl.urn.rfind("local:custom_mix:", 0) == 0) {
                    continue;
                }
                if ((!pl.urn.empty() || pl.id > 0) && !pl.title.empty()) {
                    mixes.push_back(std::move(pl));
                }
            }
        }
    } catch (...) {
        return {};
    }
    return mixes;
}

void SessionStore::recordLocalMix(const core::Playlist& mix) {
    if (recentMixesFile_.empty() || mix.title.empty() || (mix.urn.empty() && mix.id <= 0)) {
        return;
    }
    if (mix.urn.rfind("local:custom_mix:", 0) == 0) {
        return;
    }
    std::scoped_lock lock(mutex_);
    std::vector<nlohmann::json> entries;
    if (std::filesystem::exists(recentMixesFile_)) {
        std::ifstream ifs(recentMixesFile_, std::ios::binary);
        try {
            nlohmann::json existing;
            ifs >> existing;
            if (existing.is_array()) {
                for (const auto& item : existing) {
                    if (!item.is_object()) continue;
                    const std::string itemUrn = item.value("urn", "");
                    if (itemUrn.rfind("local:custom_mix:", 0) == 0) continue;
                    const int64_t itemId = item.value("id", int64_t{0});
                    const bool sameUrn = (!mix.urn.empty() && !itemUrn.empty() && itemUrn == mix.urn);
                    const bool sameId = (mix.id > 0 && itemId > 0 && itemId == mix.id);
                    if (!sameUrn && !sameId) {
                        entries.push_back(item);
                    }
                }
            }
        } catch (...) {
        }
    }

    nlohmann::json j{
        {"id", mix.id},
        {"urn", mix.urn},
        {"title", mix.title},
        {"short_title", mix.shortTitle},
        {"description", mix.description},
        {"artwork_url", mix.artworkUrl},
        {"permalink_url", mix.permalinkUrl},
        {"tracking_feature_name", mix.trackingFeatureName},
        {"is_album", mix.isAlbum},
        {"set_type", mix.isMix ? "system-playlist" : ""},
        {"track_count", mix.trackCount},
        {"duration", mix.durationMs},
        {"user", {
            {"id", mix.creatorId},
            {"username", mix.creatorName}
        }},
    };

    entries.insert(entries.begin(), std::move(j));
    if (entries.size() > 30) {
        entries.resize(30);
    }

    (void)atomicWriteJson(recentMixesFile_, nlohmann::json(entries));
}

void SessionStore::clearLocalHistory() const {
    std::scoped_lock lock(mutex_);
    std::error_code ec;
    std::filesystem::remove(historyFile_, ec);
    if (!recentMixesFile_.empty()) {
        std::filesystem::remove(recentMixesFile_, ec);
    }
}

PersistedQueueData SessionStore::loadQueue() const {
    std::scoped_lock lock(mutex_);
    PersistedQueueData out;
    if (queueFile_.empty() || !std::filesystem::exists(queueFile_)) {
        return out;
    }
    std::ifstream ifs(queueFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return out;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) {
            return out;
        }
        out.currentIndex = j.value("currentIndex", -1);
        out.shuffle = j.value("shuffle", false);
        const std::string rep = j.value("repeat", "off");
        if (rep == "all") out.repeat = core::RepeatMode::All;
        else if (rep == "one") out.repeat = core::RepeatMode::One;
        out.positionSec = std::max(0.0, j.value("positionSec", 0.0));
        out.contextKind = j.value("contextKind", "");
        out.contextId = j.value("contextId", int64_t{0});
        out.contextUrn = j.value("contextUrn", "");
        out.contextTitle = j.value("contextTitle", "");
        out.contextPermalinkUrl = j.value("contextPermalinkUrl", "");
        if (j.contains("tracks") && j["tracks"].is_array()) {
            for (const auto& item : j["tracks"]) {
                auto tr = core::parseTrackJson(item);
                if (tr.id > 0 && !tr.title.empty()) {
                    out.tracks.push_back(std::move(tr));
                }
            }
        }
        if (out.tracks.empty()) {
            out.currentIndex = -1;
        } else {
            out.currentIndex = std::clamp(out.currentIndex, 0, static_cast<int>(out.tracks.size()) - 1);
        }
    } catch (...) {
        return PersistedQueueData{};
    }
    return out;
}

namespace {

nlohmann::json readWavePrefsObjectUnlocked(const std::filesystem::path& filePath) {
    if (filePath.empty() || !std::filesystem::exists(filePath)) {
        return nlohmann::json::object();
    }
    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs.is_open()) {
        return nlohmann::json::object();
    }
    try {
        nlohmann::json j;
        ifs >> j;
        return j.is_object() ? j : nlohmann::json::object();
    } catch (...) {
        return nlohmann::json::object();
    }
}

TasteProfileSnapshot parseTasteProfileJson(const nlohmann::json& j) {
    TasteProfileSnapshot snap;
    if (!j.is_object()) {
        return snap;
    }
    snap.updatedAtSec = j.value("updatedAtSec", int64_t{0});
    if (j.contains("seedTrackIds") && j["seedTrackIds"].is_array()) {
        for (const auto& v : j["seedTrackIds"]) {
            if (v.is_number_integer()) {
                const int64_t id = v.get<int64_t>();
                if (id > 0) snap.seedTrackIds.push_back(id);
            }
        }
    }
    if (j.contains("artistIds") && j["artistIds"].is_array()) {
        for (const auto& v : j["artistIds"]) {
            if (v.is_number_integer()) {
                const int64_t id = v.get<int64_t>();
                if (id > 0) snap.artistIds.push_back(id);
            }
        }
    }
    if (j.contains("artistNames") && j["artistNames"].is_array()) {
        for (const auto& v : j["artistNames"]) {
            if (v.is_string()) {
                const std::string s = v.get<std::string>();
                if (!s.empty()) snap.artistNames.push_back(s);
            }
        }
    }
    if (j.contains("genres") && j["genres"].is_array()) {
        for (const auto& v : j["genres"]) {
            if (v.is_string()) {
                const std::string s = v.get<std::string>();
                if (!s.empty()) snap.genres.push_back(s);
            }
        }
    }
    return snap;
}

}  // namespace

std::vector<int64_t> SessionStore::loadDislikedTrackIds() const {
    std::scoped_lock lock(mutex_);
    std::vector<int64_t> ids;
    const auto j = readWavePrefsObjectUnlocked(wavePrefsFile_);
    if (j.contains("dislikedTrackIds") && j["dislikedTrackIds"].is_array()) {
        for (const auto& item : j["dislikedTrackIds"]) {
            if (item.is_number_integer()) {
                const int64_t id = item.get<int64_t>();
                if (id > 0) ids.push_back(id);
            }
        }
    }
    return ids;
}

void SessionStore::setTrackDisliked(int64_t trackId, bool disliked) {
    if (trackId <= 0 || wavePrefsFile_.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    auto j = readWavePrefsObjectUnlocked(wavePrefsFile_);
    std::vector<int64_t> ids;
    if (j.contains("dislikedTrackIds") && j["dislikedTrackIds"].is_array()) {
        for (const auto& item : j["dislikedTrackIds"]) {
            if (item.is_number_integer()) {
                const int64_t id = item.get<int64_t>();
                if (id > 0 && id != trackId) {
                    ids.push_back(id);
                }
            }
        }
    }
    if (disliked) {
        ids.insert(ids.begin(), trackId);
        if (ids.size() > 1000) {
            ids.resize(1000);
        }
    }
    j["dislikedTrackIds"] = std::move(ids);
    (void)atomicWriteJson(wavePrefsFile_, j);
}

void SessionStore::clearDislikedTrackIds() {
    if (wavePrefsFile_.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    auto j = readWavePrefsObjectUnlocked(wavePrefsFile_);
    if (!j.contains("tasteProfile")) {
        std::error_code ec;
        std::filesystem::remove(wavePrefsFile_, ec);
        return;
    }
    j["dislikedTrackIds"] = nlohmann::json::array();
    (void)atomicWriteJson(wavePrefsFile_, j);
}

TasteProfileSnapshot SessionStore::loadTasteProfile() const {
    std::scoped_lock lock(mutex_);
    const auto j = readWavePrefsObjectUnlocked(wavePrefsFile_);
    if (j.contains("tasteProfile")) {
        return parseTasteProfileJson(j["tasteProfile"]);
    }
    return {};
}

bool SessionStore::saveTasteProfile(const TasteProfileSnapshot& snapshot) const {
    if (wavePrefsFile_.empty()) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    auto j = readWavePrefsObjectUnlocked(wavePrefsFile_);
    TasteProfileSnapshot normalized = snapshot;
    if (normalized.updatedAtSec <= 0) {
        normalized.updatedAtSec = nowEpochSec();
    }
    j["tasteProfile"] = {
        {"updatedAtSec", normalized.updatedAtSec},
        {"seedTrackIds", normalized.seedTrackIds},
        {"artistIds", normalized.artistIds},
        {"artistNames", normalized.artistNames},
        {"genres", normalized.genres},
    };
    return atomicWriteJson(wavePrefsFile_, j);
}

bool SessionStore::isTasteRefreshDue(int64_t ttlSec, int64_t nowSec) const {
    const TasteProfileSnapshot snap = loadTasteProfile();
    if (snap.updatedAtSec <= 0) {
        return true;
    }
    const int64_t currentSec = nowSec > 0 ? nowSec : nowEpochSec();
    return (currentSec - snap.updatedAtSec) >= std::max<int64_t>(60, ttlSec);
}

SavedPlaybackState SessionStore::loadPlaybackState() const {
    std::scoped_lock lock(mutex_);
    SavedPlaybackState state;
    if (playbackStateFile_.empty()) {
        return state;
    }
    std::ifstream ifs(playbackStateFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return state;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) {
            return state;
        }
        state.currentIndex = j.value("currentIndex", -1);
        state.positionSec = std::max(0.0, j.value("positionSec", 0.0));
        state.shuffle = j.value("shuffle", false);
        state.repeatMode = j.value("repeatMode", std::string("off"));
        if (j.contains("context") && j["context"].is_object()) {
            const auto& cj = j["context"];
            state.ctxKind = cj.value("kind", "");
            state.ctxId = cj.value("id", int64_t{0});
            state.ctxUrn = cj.value("urn", "");
            state.ctxTitle = cj.value("title", "");
            state.ctxPermalinkUrl = cj.value("permalinkUrl", "");
        }
        if (j.contains("tracks") && j["tracks"].is_array()) {
            for (const auto& item : j["tracks"]) {
                core::Track t = core::parseTrackJson(item);
                if (t.id > 0 && !t.title.empty()) {
                    t.liked = item.value("liked", false);
                    t.reposted = item.value("reposted", false);
                    state.tracks.push_back(std::move(t));
                }
            }
        }
        if (state.tracks.empty()) {
            state.currentIndex = -1;
        } else {
            state.currentIndex = std::clamp(state.currentIndex, 0, static_cast<int>(state.tracks.size()) - 1);
        }
    } catch (...) {
        return {};
    }
    return state;
}

bool SessionStore::savePlaybackState(const SavedPlaybackState& state) const {
    if (playbackStateFile_.empty()) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    if (state.tracks.empty()) {
        std::error_code ec;
        std::filesystem::remove(playbackStateFile_, ec);
        return true;
    }

    constexpr int kMaxSavedTracks = 100;
    const int total = static_cast<int>(state.tracks.size());
    const int cur = std::clamp(state.currentIndex, 0, total - 1);
    int startIdx = 0;
    int endIdx = total;
    if (total > kMaxSavedTracks) {
        startIdx = std::max(0, cur - 30);
        endIdx = std::min(total, startIdx + kMaxSavedTracks);
        if (endIdx - startIdx < kMaxSavedTracks) {
            startIdx = std::max(0, endIdx - kMaxSavedTracks);
        }
    }

    nlohmann::json tracksArr = nlohmann::json::array();
    for (int i = startIdx; i < endIdx; ++i) {
        tracksArr.push_back(trackToStoredJson(state.tracks[static_cast<size_t>(i)]));
    }

    nlohmann::json j{
        {"tracks", std::move(tracksArr)},
        {"currentIndex", cur - startIdx},
        {"positionSec", std::max(0.0, state.positionSec)},
        {"shuffle", state.shuffle},
        {"repeatMode", state.repeatMode},
        {"context", {
            {"kind", state.ctxKind},
            {"id", state.ctxId},
            {"urn", state.ctxUrn},
            {"title", state.ctxTitle},
            {"permalinkUrl", state.ctxPermalinkUrl},
        }},
    };
    return atomicWriteJson(playbackStateFile_, j);
}

void SessionStore::clearPlaybackState() const {
    if (playbackStateFile_.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    std::error_code ec;
    std::filesystem::remove(playbackStateFile_, ec);
}

void SessionStore::saveQueue(const PersistedQueueData& data) const {
    if (queueFile_.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    nlohmann::json arr = nlohmann::json::array();
    const size_t limit = std::min<size_t>(data.tracks.size(), 250);
    for (size_t i = 0; i < limit; ++i) {
        arr.push_back(core::trackToStorageJson(data.tracks[i]));
    }
    std::string rep = "off";
    if (data.repeat == core::RepeatMode::All) rep = "all";
    else if (data.repeat == core::RepeatMode::One) rep = "one";

    const nlohmann::json j{
        {"currentIndex", data.currentIndex},
        {"shuffle", data.shuffle},
        {"repeat", rep},
        {"positionSec", data.positionSec},
        {"contextKind", data.contextKind},
        {"contextId", data.contextId},
        {"contextUrn", data.contextUrn},
        {"contextTitle", data.contextTitle},
        {"contextPermalinkUrl", data.contextPermalinkUrl},
        {"tracks", std::move(arr)},
    };
    (void)atomicWriteJson(queueFile_, j);
}

PlayStatsSummary SessionStore::loadStats() const {
    std::scoped_lock lock(mutex_);
    PlayStatsSummary summary;
    if (statsFile_.empty() || !std::filesystem::exists(statsFile_)) {
        return summary;
    }
    std::ifstream ifs(statsFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return summary;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) {
            return summary;
        }
        summary.totalPlays = j.value("totalPlays", int64_t{0});
        summary.totalDurationMs = j.value("totalDurationMs", int64_t{0});

        if (j.contains("tracks") && j["tracks"].is_object()) {
            summary.uniqueTracks = j["tracks"].size();
            for (const auto& [k, v] : j["tracks"].items()) {
                if (!v.is_object()) continue;
                StatTrackEntry st;
                if (v.contains("track")) st.track = core::parseTrackJson(v["track"]);
                st.playCount = v.value("playCount", int64_t{0});
                st.lastPlayedSec = v.value("lastPlayedSec", int64_t{0});
                if (st.track.id > 0 && !st.track.title.empty() && st.playCount > 0) {
                    summary.topTracks.push_back(std::move(st));
                }
            }
            std::sort(summary.topTracks.begin(), summary.topTracks.end(), [](const auto& a, const auto& b) {
                if (a.playCount != b.playCount) return a.playCount > b.playCount;
                return a.lastPlayedSec > b.lastPlayedSec;
            });
            if (summary.topTracks.size() > 12) summary.topTracks.resize(12);
        }

        if (j.contains("artists") && j["artists"].is_object()) {
            summary.uniqueArtists = j["artists"].size();
            for (const auto& [k, v] : j["artists"].items()) {
                if (!v.is_object()) continue;
                StatArtistEntry sa;
                sa.artistId = v.value("artistId", int64_t{0});
                sa.artistName = v.value("artistName", "");
                sa.avatarUrl = v.value("avatarUrl", "");
                sa.playCount = v.value("playCount", int64_t{0});
                sa.durationMs = v.value("durationMs", int64_t{0});
                if (!sa.artistName.empty() && sa.playCount > 0) {
                    summary.topArtists.push_back(std::move(sa));
                }
            }
            std::sort(summary.topArtists.begin(), summary.topArtists.end(), [](const auto& a, const auto& b) {
                if (a.playCount != b.playCount) return a.playCount > b.playCount;
                return a.durationMs > b.durationMs;
            });
            if (summary.topArtists.size() > 10) summary.topArtists.resize(10);
        }

        if (j.contains("mixes") && j["mixes"].is_object()) {
            for (const auto& [k, v] : j["mixes"].items()) {
                if (!v.is_object()) continue;
                StatMixEntry sm;
                sm.key = k;
                sm.id = v.value("id", int64_t{0});
                sm.urn = v.value("urn", "");
                sm.title = v.value("title", "");
                sm.artworkUrl = v.value("artworkUrl", "");
                sm.isAlbum = v.value("isAlbum", false);
                sm.isMix = v.value("isMix", false);
                sm.playCount = v.value("playCount", int64_t{0});
                if (!sm.title.empty() && sm.playCount > 0) {
                    summary.topMixes.push_back(std::move(sm));
                }
            }
            std::sort(summary.topMixes.begin(), summary.topMixes.end(), [](const auto& a, const auto& b) {
                return a.playCount > b.playCount;
            });
            if (summary.topMixes.size() > 10) summary.topMixes.resize(10);
        }
    } catch (...) {
        return PlayStatsSummary{};
    }
    return summary;
}

void SessionStore::recordStatPlay(const core::Track& track) {
    if (statsFile_.empty() || track.id <= 0 || track.title.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    nlohmann::json j = nlohmann::json::object();
    if (std::filesystem::exists(statsFile_)) {
        std::ifstream ifs(statsFile_, std::ios::binary);
        try {
            ifs >> j;
        } catch (...) {
        }
    }
    if (!j.is_object()) j = nlohmann::json::object();
    if (!j.contains("tracks") || !j["tracks"].is_object()) j["tracks"] = nlohmann::json::object();
    if (!j.contains("artists") || !j["artists"].is_object()) j["artists"] = nlohmann::json::object();
    if (!j.contains("mixes") || !j["mixes"].is_object()) j["mixes"] = nlohmann::json::object();

    j["totalPlays"] = j.value("totalPlays", int64_t{0}) + 1;
    j["totalDurationMs"] = j.value("totalDurationMs", int64_t{0}) + std::max<int64_t>(0, track.durationMs);

    const std::string tKey = std::to_string(track.id);
    int64_t tCount = 0;
    if (j["tracks"].contains(tKey) && j["tracks"][tKey].is_object()) {
        tCount = j["tracks"][tKey].value("playCount", int64_t{0});
    }
    j["tracks"][tKey] = {
        {"playCount", tCount + 1},
        {"lastPlayedSec", nowEpochSec()},
        {"track", core::trackToStorageJson(track)},
    };

    if (!track.artistName.empty()) {
        const std::string aKey = track.artistId > 0 ? std::to_string(track.artistId) : track.artistName;
        int64_t aCount = 0;
        int64_t aDur = 0;
        if (j["artists"].contains(aKey) && j["artists"][aKey].is_object()) {
            aCount = j["artists"][aKey].value("playCount", int64_t{0});
            aDur = j["artists"][aKey].value("durationMs", int64_t{0});
        }
        j["artists"][aKey] = {
            {"artistId", track.artistId},
            {"artistName", track.artistName},
            {"avatarUrl", track.artistAvatarUrl},
            {"playCount", aCount + 1},
            {"durationMs", aDur + std::max<int64_t>(0, track.durationMs)},
        };
    }

    (void)atomicWriteJson(statsFile_, j);
}

void SessionStore::recordStatMixPlay(const core::Playlist& mix) {
    if (statsFile_.empty() || mix.title.empty() || (mix.urn.empty() && mix.id <= 0)) {
        return;
    }
    std::scoped_lock lock(mutex_);
    nlohmann::json j = nlohmann::json::object();
    if (std::filesystem::exists(statsFile_)) {
        std::ifstream ifs(statsFile_, std::ios::binary);
        try {
            ifs >> j;
        } catch (...) {
        }
    }
    if (!j.is_object()) j = nlohmann::json::object();
    if (!j.contains("mixes") || !j["mixes"].is_object()) j["mixes"] = nlohmann::json::object();

    const std::string key = !mix.urn.empty() ? mix.urn : std::to_string(mix.id);
    int64_t mCount = 0;
    if (j["mixes"].contains(key) && j["mixes"][key].is_object()) {
        mCount = j["mixes"][key].value("playCount", int64_t{0});
    }
    j["mixes"][key] = {
        {"id", mix.id},
        {"urn", mix.urn},
        {"title", mix.title},
        {"artworkUrl", mix.artworkUrl},
        {"isAlbum", mix.isAlbum},
        {"isMix", mix.isMix},
        {"playCount", mCount + 1},
    };
    (void)atomicWriteJson(statsFile_, j);
}

void SessionStore::clearStats() const {
    if (statsFile_.empty()) return;
    std::scoped_lock lock(mutex_);
    std::error_code ec;
    std::filesystem::remove(statsFile_, ec);
}

std::vector<OfflineTrackEntry> SessionStore::loadOfflineTracks() const {
    std::scoped_lock lock(mutex_);
    std::vector<OfflineTrackEntry> out;
    if (offlineIndexFile_.empty() || !std::filesystem::exists(offlineIndexFile_)) {
        return out;
    }
    std::ifstream ifs(offlineIndexFile_, std::ios::binary);
    if (!ifs.is_open()) {
        return out;
    }
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_array()) {
            return out;
        }
        for (const auto& item : j) {
            if (!item.is_object()) continue;
            OfflineTrackEntry e;
            e.localPath = item.value("localPath", "");
            if (e.localPath.empty() || !std::filesystem::exists(std::filesystem::path(e.localPath))) {
                continue;
            }
            if (item.contains("track")) e.track = core::parseTrackJson(item["track"]);
            if (e.track.id <= 0 || e.track.title.empty()) continue;
            e.track.offlineCached = true;
            e.format = item.value("format", "mp3");
            e.sizeBytes = item.value("sizeBytes", int64_t{0});
            e.savedAtSec = item.value("savedAtSec", int64_t{0});
            out.push_back(std::move(e));
        }
    } catch (...) {
        return {};
    }
    return out;
}

std::optional<OfflineTrackEntry> SessionStore::findOfflineTrack(int64_t trackId) const {
    const auto all = loadOfflineTracks();
    for (const auto& e : all) {
        if (e.track.id == trackId) {
            return e;
        }
    }
    return std::nullopt;
}

void SessionStore::saveOfflineTrack(const OfflineTrackEntry& entry) const {
    if (offlineIndexFile_.empty() || entry.track.id <= 0 || entry.localPath.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    nlohmann::json arr = nlohmann::json::array();
    if (std::filesystem::exists(offlineIndexFile_)) {
        std::ifstream ifs(offlineIndexFile_, std::ios::binary);
        try {
            nlohmann::json existing;
            ifs >> existing;
            if (existing.is_array()) {
                for (const auto& item : existing) {
                    if (item.is_object() && item.contains("track") &&
                        item["track"].value("id", int64_t{0}) != entry.track.id) {
                        arr.push_back(item);
                    }
                }
            }
        } catch (...) {
        }
    }
    nlohmann::json item{
        {"localPath", entry.localPath},
        {"format", entry.format},
        {"sizeBytes", entry.sizeBytes},
        {"savedAtSec", entry.savedAtSec > 0 ? entry.savedAtSec : nowEpochSec()},
        {"track", core::trackToStorageJson(entry.track)},
    };
    arr.insert(arr.begin(), std::move(item));
    (void)atomicWriteJson(offlineIndexFile_, arr);
}

bool SessionStore::removeOfflineTrack(int64_t trackId) const {
    if (offlineIndexFile_.empty() || trackId <= 0) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    if (!std::filesystem::exists(offlineIndexFile_)) {
        return false;
    }
    bool removed = false;
    std::string pathToRemove;
    nlohmann::json arr = nlohmann::json::array();
    {
        std::ifstream ifs(offlineIndexFile_, std::ios::binary);
        try {
            nlohmann::json existing;
            ifs >> existing;
            if (existing.is_array()) {
                for (const auto& item : existing) {
                    if (item.is_object() && item.contains("track") &&
                        item["track"].value("id", int64_t{0}) == trackId) {
                        removed = true;
                        pathToRemove = item.value("localPath", "");
                        continue;
                    }
                    arr.push_back(item);
                }
            }
        } catch (...) {
            return false;
        }
    }
    if (!pathToRemove.empty()) {
        std::error_code ec;
        std::filesystem::remove(std::filesystem::path(pathToRemove), ec);
    }
    if (removed) {
        (void)atomicWriteJson(offlineIndexFile_, arr);
    }
    return removed;
}

namespace {

nlohmann::json customMixEntryToJson(const CustomMixEntry& entry) {
    nlohmann::json seedsArr = nlohmann::json::array();
    for (const auto& s : entry.seeds) {
        if (s.id > 0) seedsArr.push_back(core::trackToStorageJson(s));
    }
    nlohmann::json tracksArr = nlohmann::json::array();
    for (const auto& t : entry.tracks) {
        if (t.id > 0) tracksArr.push_back(core::trackToStorageJson(t));
    }
    return nlohmann::json{
        {"id", entry.id},
        {"title", entry.title},
        {"query", entry.query},
        {"artworkUrl", entry.artworkUrl},
        {"createdAtSec", entry.createdAtSec > 0 ? entry.createdAtSec : nowEpochSec()},
        {"saved", entry.saved},
        {"seeds", std::move(seedsArr)},
        {"tracks", std::move(tracksArr)},
    };
}

CustomMixEntry parseCustomMixEntryJson(const nlohmann::json& j) {
    CustomMixEntry entry;
    if (!j.is_object()) return entry;
    entry.id = j.value("id", "");
    entry.title = j.value("title", "");
    entry.query = j.value("query", "");
    entry.artworkUrl = j.value("artworkUrl", "");
    entry.createdAtSec = j.value("createdAtSec", int64_t{0});
    entry.saved = j.value("saved", false);
    if (j.contains("seeds") && j["seeds"].is_array()) {
        for (const auto& item : j["seeds"]) {
            core::Track t = core::parseTrackJson(item);
            if (t.id > 0 && !t.title.empty()) {
                entry.seeds.push_back(std::move(t));
            }
        }
    }
    if (j.contains("tracks") && j["tracks"].is_array()) {
        for (const auto& item : j["tracks"]) {
            core::Track t = core::parseTrackJson(item);
            if (t.id > 0 && !t.title.empty()) {
                entry.tracks.push_back(std::move(t));
            }
        }
    }
    return entry;
}

bool sameMixSignature(const CustomMixEntry& a, const CustomMixEntry& b) {
    if (!a.id.empty() && a.id == b.id) return true;
    if (!a.seeds.empty() && a.seeds.size() == b.seeds.size()) {
        std::vector<int64_t> sa;
        std::vector<int64_t> sb;
        for (const auto& s : a.seeds) sa.push_back(s.id);
        for (const auto& s : b.seeds) sb.push_back(s.id);
        std::sort(sa.begin(), sa.end());
        std::sort(sb.begin(), sb.end());
        return sa == sb;
    }
    return !a.query.empty() && a.query == b.query;
}

CustomMixLibraryData readCustomMixesUnlocked(const std::filesystem::path& filePath) {
    CustomMixLibraryData data;
    if (filePath.empty() || !std::filesystem::exists(filePath)) {
        return data;
    }
    std::ifstream ifs(filePath, std::ios::binary);
    if (!ifs.is_open()) return data;
    try {
        nlohmann::json j;
        ifs >> j;
        if (!j.is_object()) return data;
        if (j.contains("savedMixes") && j["savedMixes"].is_array()) {
            for (const auto& item : j["savedMixes"]) {
                auto entry = parseCustomMixEntryJson(item);
                if (!entry.id.empty() && !entry.tracks.empty()) {
                    entry.saved = true;
                    data.savedMixes.push_back(std::move(entry));
                }
            }
        }
        if (j.contains("mixHistory") && j["mixHistory"].is_array()) {
            for (const auto& item : j["mixHistory"]) {
                auto entry = parseCustomMixEntryJson(item);
                if (!entry.id.empty() && !entry.tracks.empty()) {
                    data.mixHistory.push_back(std::move(entry));
                }
            }
        }
    } catch (...) {
        return {};
    }
    return data;
}

bool writeCustomMixesUnlocked(const std::filesystem::path& filePath, const CustomMixLibraryData& data) {
    nlohmann::json savedArr = nlohmann::json::array();
    for (const auto& s : data.savedMixes) {
        savedArr.push_back(customMixEntryToJson(s));
    }
    nlohmann::json histArr = nlohmann::json::array();
    for (const auto& h : data.mixHistory) {
        histArr.push_back(customMixEntryToJson(h));
    }
    return atomicWriteJson(filePath, nlohmann::json{
        {"savedMixes", std::move(savedArr)},
        {"mixHistory", std::move(histArr)},
    });
}

}  // namespace

CustomMixLibraryData SessionStore::loadCustomMixes() const {
    std::scoped_lock lock(mutex_);
    auto data = readCustomMixesUnlocked(customMixesFile_);
    for (auto& h : data.mixHistory) {
        h.saved = std::any_of(data.savedMixes.begin(), data.savedMixes.end(), [&](const auto& s) {
            return s.id == h.id;
        });
    }
    return data;
}

void SessionStore::recordCustomMixHistory(const CustomMixEntry& entry) {
    if (customMixesFile_.empty() || entry.id.empty() || entry.tracks.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    auto data = readCustomMixesUnlocked(customMixesFile_);
    CustomMixEntry next = entry;
    if (next.createdAtSec <= 0) {
        next.createdAtSec = nowEpochSec();
    }
    const bool alreadySaved = std::any_of(data.savedMixes.begin(), data.savedMixes.end(), [&](const auto& s) {
        return s.id == next.id;
    });
    next.saved = next.saved || alreadySaved;

    std::vector<CustomMixEntry> deduped;
    deduped.push_back(next);
    for (auto& old : data.mixHistory) {
        if (!sameMixSignature(old, next)) {
            deduped.push_back(std::move(old));
        }
    }
    if (deduped.size() > 40) {
        deduped.resize(40);
    }
    data.mixHistory = std::move(deduped);
    (void)writeCustomMixesUnlocked(customMixesFile_, data);
}

bool SessionStore::saveCustomMix(const CustomMixEntry& entry) {
    if (customMixesFile_.empty() || entry.id.empty() || entry.tracks.empty()) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    auto data = readCustomMixesUnlocked(customMixesFile_);
    CustomMixEntry toSave = entry;
    toSave.saved = true;
    if (toSave.createdAtSec <= 0) {
        toSave.createdAtSec = nowEpochSec();
    }
    std::vector<CustomMixEntry> nextSaved;
    nextSaved.push_back(toSave);
    for (auto& s : data.savedMixes) {
        if (s.id != toSave.id) {
            nextSaved.push_back(std::move(s));
        }
    }
    if (nextSaved.size() > 60) {
        nextSaved.resize(60);
    }
    data.savedMixes = std::move(nextSaved);
    for (auto& h : data.mixHistory) {
        if (h.id == toSave.id) {
            h.title = toSave.title;
            h.saved = true;
        }
    }
    return writeCustomMixesUnlocked(customMixesFile_, data);
}

bool SessionStore::removeSavedCustomMix(std::string_view id) {
    if (customMixesFile_.empty() || id.empty()) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    auto data = readCustomMixesUnlocked(customMixesFile_);
    const size_t before = data.savedMixes.size();
    data.savedMixes.erase(
        std::remove_if(data.savedMixes.begin(), data.savedMixes.end(), [&](const auto& s) {
            return s.id == id;
        }),
        data.savedMixes.end());
    for (auto& h : data.mixHistory) {
        if (h.id == id) h.saved = false;
    }
    if (data.savedMixes.size() == before) {
        return false;
    }
    return writeCustomMixesUnlocked(customMixesFile_, data);
}

bool SessionStore::removeCustomMixHistoryItem(std::string_view id) {
    if (customMixesFile_.empty() || id.empty()) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    auto data = readCustomMixesUnlocked(customMixesFile_);
    const size_t before = data.mixHistory.size();
    data.mixHistory.erase(
        std::remove_if(data.mixHistory.begin(), data.mixHistory.end(), [&](const auto& h) {
            return h.id == id;
        }),
        data.mixHistory.end());
    if (data.mixHistory.size() == before) {
        return false;
    }
    return writeCustomMixesUnlocked(customMixesFile_, data);
}

void SessionStore::clearCustomMixHistory() {
    if (customMixesFile_.empty()) {
        return;
    }
    std::scoped_lock lock(mutex_);
    auto data = readCustomMixesUnlocked(customMixesFile_);
    data.mixHistory.clear();
    (void)writeCustomMixesUnlocked(customMixesFile_, data);
}

namespace {

std::vector<SavedAccountData> readAccountsUnlocked(const std::filesystem::path& filePath) {
    std::vector<SavedAccountData> out;
    if (filePath.empty()) {
        return out;
    }
    std::error_code ec;
    if (!std::filesystem::exists(filePath, ec)) {
        return out;
    }
    std::ifstream in(filePath, std::ios::binary);
    if (!in.is_open()) {
        return out;
    }
    try {
        nlohmann::json j;
        in >> j;
        if (j.is_object() && j.contains("accounts") && j["accounts"].is_array()) {
            for (const auto& item : j["accounts"]) {
                if (!item.is_object()) continue;
                SavedAccountData acc;
                acc.userId = item.value("userId", int64_t{0});
                acc.username = item.value("username", std::string{});
                acc.avatarUrl = item.value("avatarUrl", std::string{});
                acc.permalinkUrl = item.value("permalinkUrl", std::string{});
                acc.oauthToken = item.value("oauthToken", std::string{});
                acc.clientId = item.value("clientId", std::string{});
                acc.refreshToken = item.value("refreshToken", std::string{});
                acc.lastUsedSec = item.value("lastUsedSec", int64_t{0});
                if (acc.userId > 0 && !acc.oauthToken.empty()) {
                    out.push_back(std::move(acc));
                }
            }
        }
    } catch (...) {
        return {};
    }
    std::stable_sort(out.begin(), out.end(), [](const SavedAccountData& a, const SavedAccountData& b) {
        return a.lastUsedSec > b.lastUsedSec;
    });
    return out;
}

bool writeAccountsUnlocked(
    const std::filesystem::path& filePath,
    const std::vector<SavedAccountData>& accounts) {
    nlohmann::json arr = nlohmann::json::array();
    for (const auto& acc : accounts) {
        arr.push_back(nlohmann::json{
            {"userId", acc.userId},
            {"username", acc.username},
            {"avatarUrl", acc.avatarUrl},
            {"permalinkUrl", acc.permalinkUrl},
            {"oauthToken", acc.oauthToken},
            {"clientId", acc.clientId},
            {"refreshToken", acc.refreshToken},
            {"lastUsedSec", acc.lastUsedSec},
        });
    }
    return atomicWriteJson(filePath, nlohmann::json{{"accounts", std::move(arr)}});
}

}  // namespace

std::vector<SavedAccountData> SessionStore::loadAccounts() const {
    std::scoped_lock lock(mutex_);
    return readAccountsUnlocked(accountsFile_);
}

bool SessionStore::upsertAccount(const SavedAccountData& account) const {
    if (accountsFile_.empty() || account.userId <= 0 || account.oauthToken.empty()) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    auto accounts = readAccountsUnlocked(accountsFile_);
    SavedAccountData entry = account;
    if (entry.lastUsedSec <= 0) {
        entry.lastUsedSec = std::chrono::duration_cast<std::chrono::seconds>(
            std::chrono::system_clock::now().time_since_epoch()).count();
    }
    bool updated = false;
    for (auto& existing : accounts) {
        if (existing.userId == entry.userId) {
            if (entry.username.empty()) entry.username = existing.username;
            if (entry.avatarUrl.empty()) entry.avatarUrl = existing.avatarUrl;
            if (entry.permalinkUrl.empty()) entry.permalinkUrl = existing.permalinkUrl;
            if (entry.clientId.empty()) entry.clientId = existing.clientId;
            if (entry.refreshToken.empty()) entry.refreshToken = existing.refreshToken;
            existing = std::move(entry);
            updated = true;
            break;
        }
    }
    if (!updated) {
        accounts.push_back(std::move(entry));
    }
    std::stable_sort(accounts.begin(), accounts.end(), [](const SavedAccountData& a, const SavedAccountData& b) {
        return a.lastUsedSec > b.lastUsedSec;
    });
    if (accounts.size() > 12) {
        accounts.resize(12);
    }
    return writeAccountsUnlocked(accountsFile_, accounts);
}

bool SessionStore::removeAccount(int64_t userId) const {
    if (accountsFile_.empty() || userId <= 0) {
        return false;
    }
    std::scoped_lock lock(mutex_);
    auto accounts = readAccountsUnlocked(accountsFile_);
    const size_t before = accounts.size();
    accounts.erase(
        std::remove_if(accounts.begin(), accounts.end(), [&](const SavedAccountData& a) {
            return a.userId == userId;
        }),
        accounts.end());
    if (accounts.size() == before) {
        return false;
    }
    return writeAccountsUnlocked(accountsFile_, accounts);
}

}  // namespace our::soundcloud
