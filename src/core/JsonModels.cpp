#include "core/JsonModels.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <cmath>
#include <unordered_set>

namespace our::core {

namespace {

std::string getString(const nlohmann::json& j, std::string_view key) {
    if (!j.is_object()) {
        return {};
    }
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) {
        return {};
    }
    if (it->is_string()) {
        return it->get<std::string>();
    }
    return {};
}

int64_t getInt64(const nlohmann::json& j, std::string_view key, int64_t fallback = 0) {
    if (!j.is_object()) {
        return fallback;
    }
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) {
        return fallback;
    }
    if (it->is_number_integer()) {
        return it->get<int64_t>();
    }
    if (it->is_number_float()) {
        return static_cast<int64_t>(it->get<double>());
    }
    return fallback;
}

bool getBool(const nlohmann::json& j, std::string_view key, bool fallback = false) {
    if (!j.is_object()) {
        return fallback;
    }
    auto it = j.find(key);
    if (it == j.end() || it->is_null()) {
        return fallback;
    }
    if (it->is_boolean()) {
        return it->get<bool>();
    }
    return fallback;
}

std::string resolvePlaylistArtwork(const nlohmann::json& j, const std::vector<Track>& tracks) {
    std::string art = getString(j, "artwork_url");
    if (art.empty()) {
        art = getString(j, "calculated_artwork_url");
    }
    if (!art.empty()) {
        return upgradeArtworkUrl(art);
    }
    for (const auto& t : tracks) {
        if (!t.artworkUrl.empty()) {
            return t.artworkUrl;
        }
    }
    if (j.contains("user") && j["user"].is_object()) {
        return upgradeArtworkUrl(getString(j["user"], "avatar_url"));
    }
    return {};
}

}  // namespace

User parseUserJson(const nlohmann::json& j) {
    User u;
    if (!j.is_object()) {
        return u;
    }
    u.id = getInt64(j, "id");
    u.username = getString(j, "username");
    if (u.username.empty()) {
        u.username = getString(j, "full_name");
    }
    u.permalinkUrl = getString(j, "permalink_url");
    u.avatarUrl = upgradeArtworkUrl(getString(j, "avatar_url"), "t300x300");
    u.city = getString(j, "city");
    u.country = getString(j, "country_code");
    u.description = getString(j, "description");
    u.followersCount = getInt64(j, "followers_count");
    u.followingsCount = getInt64(j, "followings_count");
    u.trackCount = getInt64(j, "track_count");
    u.playlistCount = getInt64(j, "playlist_count");
    u.likesCount = getInt64(j, "likes_count");
    u.verified = getBool(j, "verified");
    return u;
}

Track parseTrackJson(const nlohmann::json& j) {
    Track t;
    if (!j.is_object()) {
        return t;
    }
    t.id = getInt64(j, "id");
    t.urn = getString(j, "urn");
    t.title = getString(j, "title");
    t.genre = getString(j, "genre");
    t.description = getString(j, "description");
    t.tagList = getString(j, "tag_list");
    t.waveformUrl = getString(j, "waveform_url");
    t.permalinkUrl = getString(j, "permalink_url");
    t.durationMs = getInt64(j, "duration");
    t.fullDurationMs = getInt64(j, "full_duration", t.durationMs);
    t.playbackCount = getInt64(j, "playback_count");
    t.likesCount = getInt64(j, "likes_count");
    t.repostsCount = getInt64(j, "reposts_count");
    t.commentCount = getInt64(j, "comment_count");
    t.createdAt = getString(j, "created_at");
    t.policy = getString(j, "policy");
    t.trackAuthorization = getString(j, "track_authorization");

    if (j.contains("user") && j["user"].is_object()) {
        const auto& u = j["user"];
        t.artistId = getInt64(u, "id");
        t.artistName = getString(u, "username");
        t.artistAvatarUrl = upgradeArtworkUrl(getString(u, "avatar_url"), "t300x300");
    }

    std::string art = getString(j, "artwork_url");
    if (art.empty() && !t.artistAvatarUrl.empty()) {
        art = t.artistAvatarUrl;
    }
    t.artworkUrl = upgradeArtworkUrl(art);

    if (j.contains("media") && j["media"].is_object() &&
        j["media"].contains("transcodings") && j["media"]["transcodings"].is_array()) {
        for (const auto& item : j["media"]["transcodings"]) {
            if (!item.is_object()) {
                continue;
            }
            Transcoding tc;
            tc.url = getString(item, "url");
            tc.preset = getString(item, "preset");
            tc.quality = getString(item, "quality");
            tc.snipped = getBool(item, "snipped");
            if (item.contains("format") && item["format"].is_object()) {
                tc.protocol = getString(item["format"], "protocol");
                tc.mimeType = getString(item["format"], "mime_type");
            }
            if (!tc.url.empty()) {
                t.transcodings.push_back(std::move(tc));
            }
        }
    }

    t.isSnipped = (t.policy == "SNIP") ||
                  (!t.transcodings.empty() &&
                   std::all_of(t.transcodings.begin(), t.transcodings.end(),
                               [](const Transcoding& tc) { return tc.snipped; }));

    return t;
}

Comment parseCommentJson(const nlohmann::json& j) {
    Comment c;
    if (!j.is_object()) {
        return c;
    }
    c.id = getInt64(j, "id");
    c.body = getString(j, "body");
    c.createdAt = getString(j, "created_at");
    c.timestampMs = getInt64(j, "timestamp", -1);
    if (j.contains("user") && j["user"].is_object()) {
        const auto& u = j["user"];
        c.userId = getInt64(u, "id");
        c.username = getString(u, "username");
        if (c.username.empty()) {
            c.username = getString(u, "full_name");
        }
        c.avatarUrl = upgradeArtworkUrl(getString(u, "avatar_url"), "t300x300");
    }
    return c;
}

CommentCollection parseCommentsJson(const nlohmann::json& j) {
    CommentCollection out;
    if (!j.is_object()) {
        return out;
    }
    out.nextHref = getString(j, "next_href");
    if (!j.contains("collection") || !j["collection"].is_array()) {
        return out;
    }
    for (const auto& item : j["collection"]) {
        Comment c = parseCommentJson(item);
        if (c.id > 0 && !c.body.empty()) {
            out.comments.push_back(std::move(c));
        }
    }
    return out;
}

Playlist parsePlaylistJson(const nlohmann::json& j) {
    Playlist p;
    if (!j.is_object()) {
        return p;
    }
    p.id = getInt64(j, "id");
    p.urn = getString(j, "urn");
    if (p.urn.empty()) {
        p.urn = getString(j, "id");
    }
    p.title = getString(j, "title");
    p.shortTitle = getString(j, "short_title");
    if (p.title.empty()) {
        p.title = p.shortTitle;
    }
    p.trackingFeatureName = getString(j, "tracking_feature_name");
    p.description = getString(j, "description");
    if (p.description.empty()) {
        p.description = getString(j, "short_description");
    }
    p.permalinkUrl = getString(j, "permalink_url");
    p.isAlbum = getBool(j, "is_album");
    const std::string sharing = getString(j, "sharing");
    p.isPublic = (sharing != "private");
    p.trackCount = static_cast<int>(getInt64(j, "track_count"));
    p.durationMs = getInt64(j, "duration");
    p.isMix = (getString(j, "set_type") == "system-playlist") ||
              (getString(j, "kind") == "system-playlist") ||
              (p.urn.find("system-playlists") != std::string::npos);

    if (j.contains("user") && j["user"].is_object()) {
        p.creatorId = getInt64(j["user"], "id");
        p.creatorName = getString(j["user"], "username");
    } else if (j.contains("made_for") && j["made_for"].is_object()) {
        p.creatorId = getInt64(j["made_for"], "id");
        p.creatorName = getString(j["made_for"], "username");
    }

    if (j.contains("tracks") && j["tracks"].is_array()) {
        for (const auto& item : j["tracks"]) {
            if (!item.is_object()) {
                continue;
            }
            Track t = parseTrackJson(item);
            if (t.id <= 0) {
                continue;
            }
            if (t.isStub()) {
                p.stubTrackIds.push_back(t.id);
            }
            p.tracks.push_back(std::move(t));
        }
    }

    if (p.trackCount == 0 && !p.tracks.empty()) {
        p.trackCount = static_cast<int>(p.tracks.size());
    }

    p.artworkUrl = resolvePlaylistArtwork(j, p.tracks);
    return p;
}

std::vector<MixSection> parseMixedSelectionsJson(const nlohmann::json& j) {
    std::vector<MixSection> sections;
    if (!j.is_object() || !j.contains("collection") || !j["collection"].is_array()) {
        return sections;
    }
    for (const auto& entry : j["collection"]) {
        if (!entry.is_object()) {
            continue;
        }
        MixSection sec;
        sec.urn = getString(entry, "urn");
        sec.title = getString(entry, "title");
        sec.subtitle = getString(entry, "description");

        if (entry.contains("items") && entry["items"].is_object() &&
            entry["items"].contains("collection") && entry["items"]["collection"].is_array()) {
            std::unordered_set<std::string> seenKeys;
            for (const auto& item : entry["items"]["collection"]) {
                if (!item.is_object()) {
                    continue;
                }
                const std::string kind = getString(item, "kind");
                if (kind == "playlist" || kind == "system-playlist" || item.contains("tracks") || item.contains("track_count")) {
                    Playlist pl = parsePlaylistJson(item);
                    if (kind == "system-playlist") {
                        pl.isMix = true;
                    }
                    const std::string dedupKey = !pl.urn.empty()
                                                     ? pl.urn
                                                     : (pl.id > 0 ? std::to_string(pl.id) : pl.title);
                    if (!pl.title.empty() && seenKeys.insert(dedupKey).second) {
                        sec.items.push_back(std::move(pl));
                    }
                }
            }
        }
        if (!sec.title.empty() && !sec.items.empty()) {
            sections.push_back(std::move(sec));
        }
    }
    return sections;
}

FeedCollection parseStreamJson(const nlohmann::json& j) {
    FeedCollection fc;
    if (!j.is_object()) {
        return fc;
    }
    fc.nextHref = getString(j, "next_href");
    if (!j.contains("collection") || !j["collection"].is_array()) {
        return fc;
    }
    std::unordered_set<int64_t> seenTrackIds;
    std::unordered_set<std::string> seenPlaylistKeys;
    for (const auto& entry : j["collection"]) {
        if (!entry.is_object()) {
            continue;
        }
        const std::string type = getString(entry, "type");
        std::string reposter;
        if (type.find("repost") != std::string::npos && entry.contains("user") && entry["user"].is_object()) {
            reposter = getString(entry["user"], "username");
        }

        const nlohmann::json* itemObj = nullptr;
        bool explicitPlaylist = false;
        if (entry.contains("track") && entry["track"].is_object()) {
            itemObj = &entry["track"];
        } else if (entry.contains("playlist") && entry["playlist"].is_object()) {
            itemObj = &entry["playlist"];
            explicitPlaylist = true;
        } else if (entry.contains("origin") && entry["origin"].is_object()) {
            itemObj = &entry["origin"];
        } else {
            const std::string entryKind = getString(entry, "kind");
            if (entryKind == "track" || entryKind == "playlist" || entryKind == "system-playlist") {
                itemObj = &entry;
            }
        }
        if (!itemObj) {
            continue;
        }

        const std::string itemKind = getString(*itemObj, "kind");
        const bool isPl = explicitPlaylist || itemKind == "playlist" || itemKind == "system-playlist" ||
                          itemObj->contains("tracks");
        if (isPl) {
            Playlist p = parsePlaylistJson(*itemObj);
            if (p.id > 0 && !p.title.empty()) {
                const std::string pKey = !p.urn.empty() ? p.urn : std::to_string(p.id);
                if (seenPlaylistKeys.insert(pKey).second) {
                    fc.playlists.push_back(p);
                }
                for (auto& pt : p.tracks) {
                    if (!pt.isStub() && pt.id > 0 && !pt.title.empty() && seenTrackIds.insert(pt.id).second) {
                        if (!reposter.empty() && pt.repostedBy.empty()) {
                            pt.repostedBy = reposter;
                        }
                        fc.tracks.push_back(std::move(pt));
                    }
                }
            }
        } else {
            Track t = parseTrackJson(*itemObj);
            if (!reposter.empty()) {
                t.repostedBy = std::move(reposter);
            }
            if (t.id > 0 && !t.title.empty() && seenTrackIds.insert(t.id).second) {
                fc.tracks.push_back(std::move(t));
            }
        }
    }
    return fc;
}

FeedCollection parseCollectionJson(const nlohmann::json& j, std::string_view kindHint) {
    FeedCollection fc;
    if (!j.is_object()) {
        return fc;
    }
    fc.nextHref = getString(j, "next_href");
    if (!j.contains("collection") || !j["collection"].is_array()) {
        return fc;
    }
    for (const auto& item : j["collection"]) {
        if (!item.is_object()) {
            continue;
        }
        // Handle /me/likes or /me/library/all wrapped objects { track: {...} } or { playlist: {...} }
        if (item.contains("track") && item["track"].is_object()) {
            Track t = parseTrackJson(item["track"]);
            if (t.id > 0 && !t.title.empty()) {
                fc.tracks.push_back(std::move(t));
            }
            continue;
        }
        if (item.contains("playlist") && item["playlist"].is_object()) {
            Playlist p = parsePlaylistJson(item["playlist"]);
            if (p.id > 0 && !p.title.empty()) {
                fc.playlists.push_back(std::move(p));
            }
            continue;
        }
        if (item.contains("system_playlist") && item["system_playlist"].is_object()) {
            Playlist p = parsePlaylistJson(item["system_playlist"]);
            p.isMix = true;
            if ((!p.urn.empty() || p.id > 0) && !p.title.empty()) {
                fc.playlists.push_back(std::move(p));
            }
            continue;
        }

        const std::string kind = getString(item, "kind");
        const std::string effKind = kind.empty() ? std::string(kindHint) : kind;

        if (effKind == "track") {
            Track t = parseTrackJson(item);
            if (t.id > 0 && !t.title.empty()) {
                fc.tracks.push_back(std::move(t));
            }
        } else if (effKind == "playlist" || effKind == "system-playlist") {
            Playlist p = parsePlaylistJson(item);
            if (p.id > 0 && !p.title.empty()) {
                fc.playlists.push_back(std::move(p));
            }
        } else if (effKind == "user") {
            User u = parseUserJson(item);
            if (u.id > 0 && !u.username.empty()) {
                fc.users.push_back(std::move(u));
            }
        }
    }
    return fc;
}

FeedCollection parseChartsJson(const nlohmann::json& j) {
    FeedCollection fc;
    if (!j.is_object()) {
        return fc;
    }
    fc.nextHref = getString(j, "next_href");
    if (!j.contains("collection") || !j["collection"].is_array()) {
        return fc;
    }
    for (const auto& entry : j["collection"]) {
        if (!entry.is_object() || !entry.contains("track") || !entry["track"].is_object()) {
            continue;
        }
        Track t = parseTrackJson(entry["track"]);
        if (t.id > 0 && !t.title.empty()) {
            fc.tracks.push_back(std::move(t));
        }
    }
    return fc;
}

WaveformData parseWaveformJson(const nlohmann::json& j, int targetBars) {
    WaveformData wf;
    if (!j.is_object() || !j.contains("samples") || !j["samples"].is_array()) {
        return wf;
    }
    wf.width = static_cast<int>(getInt64(j, "width"));
    wf.height = static_cast<int>(getInt64(j, "height", 140));
    const double maxH = wf.height > 0 ? static_cast<double>(wf.height) : 140.0;

    std::vector<float> raw;
    raw.reserve(j["samples"].size());
    for (const auto& val : j["samples"]) {
        if (val.is_number()) {
            const float norm = static_cast<float>(std::clamp(val.get<double>() / maxH, 0.04, 1.0));
            raw.push_back(norm);
        }
    }
    if (raw.empty()) {
        return wf;
    }
    if (targetBars <= 0 || static_cast<int>(raw.size()) <= targetBars) {
        wf.samples = std::move(raw);
        return wf;
    }
    wf.samples.resize(static_cast<size_t>(targetBars), 0.1f);
    const double step = static_cast<double>(raw.size()) / static_cast<double>(targetBars);
    for (int i = 0; i < targetBars; ++i) {
        const size_t start = static_cast<size_t>(std::floor(i * step));
        const size_t end = std::min(raw.size(), static_cast<size_t>(std::ceil((i + 1) * step)));
        float peak = 0.05f;
        for (size_t idx = start; idx < end; ++idx) {
            peak = std::max(peak, raw[idx]);
        }
        wf.samples[static_cast<size_t>(i)] = peak;
    }
    return wf;
}

nlohmann::json trackToJson(const Track& t) {
    return nlohmann::json{
        {"id", t.id},
        {"urn", t.urn},
        {"title", t.title},
        {"artistName", t.artistName},
        {"artistId", t.artistId},
        {"artistAvatarUrl", t.artistAvatarUrl},
        {"genre", t.genre},
        {"description", t.description},
        {"tagList", t.tagList},
        {"createdAt", t.createdAt},
        {"artworkUrl", t.artworkUrl},
        {"waveformUrl", t.waveformUrl},
        {"permalinkUrl", t.permalinkUrl},
        {"durationMs", t.durationMs},
        {"fullDurationMs", t.fullDurationMs},
        {"playbackCount", t.playbackCount},
        {"likesCount", t.likesCount},
        {"repostsCount", t.repostsCount},
        {"commentCount", t.commentCount},
        {"policy", t.policy},
        {"repostedBy", t.repostedBy},
        {"liked", t.liked},
        {"reposted", t.reposted},
        {"offlineCached", t.offlineCached},
        {"isSnipped", t.isSnipped},
        {"playable", t.isPlayable()},
    };
}

nlohmann::json trackToStorageJson(const Track& track) {
    nlohmann::json j{
        {"id", track.id},
        {"urn", track.urn},
        {"title", track.title},
        {"genre", track.genre},
        {"description", track.description},
        {"tag_list", track.tagList},
        {"created_at", track.createdAt},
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

nlohmann::json commentToJson(const Comment& c) {
    return nlohmann::json{
        {"id", c.id},
        {"body", c.body},
        {"createdAt", c.createdAt},
        {"timestampMs", c.timestampMs},
        {"userId", c.userId},
        {"username", c.username},
        {"avatarUrl", c.avatarUrl},
    };
}
nlohmann::json userToJson(const User& u) {
    return nlohmann::json{
        {"id", u.id},
        {"username", u.username},
        {"permalinkUrl", u.permalinkUrl},
        {"avatarUrl", u.avatarUrl},
        {"city", u.city},
        {"country", u.country},
        {"description", u.description},
        {"followersCount", u.followersCount},
        {"followingsCount", u.followingsCount},
        {"trackCount", u.trackCount},
        {"playlistCount", u.playlistCount},
        {"likesCount", u.likesCount},
        {"verified", u.verified},
        {"followed", u.followed},
    };
}

nlohmann::json playlistToJson(const Playlist& p, bool includeTracks) {
    nlohmann::json j{
        {"id", p.id},
        {"urn", p.urn},
        {"title", p.title},
        {"shortTitle", p.shortTitle},
        {"description", p.description},
        {"artworkUrl", p.artworkUrl},
        {"permalinkUrl", p.permalinkUrl},
        {"creatorName", p.creatorName},
        {"creatorId", p.creatorId},
        {"trackingFeatureName", p.trackingFeatureName},
        {"isAlbum", p.isAlbum},
        {"isMix", p.isMix},
        {"isPublic", p.isPublic},
        {"trackCount", p.trackCount},
        {"durationMs", p.durationMs},
    };
    if (includeTracks) {
        nlohmann::json arr = nlohmann::json::array();
        for (const auto& t : p.tracks) {
            if (!t.isStub()) {
                arr.push_back(trackToJson(t));
            }
        }
        j["tracks"] = std::move(arr);
    }
    return j;
}

nlohmann::json mixSectionToJson(const MixSection& s) {
    nlohmann::json items = nlohmann::json::array();
    for (const auto& pl : s.items) {
        items.push_back(playlistToJson(pl, false));
    }
    return nlohmann::json{
        {"urn", s.urn},
        {"title", s.title},
        {"subtitle", s.subtitle},
        {"items", std::move(items)},
    };
}

std::string safeJsonDump(const nlohmann::json& j, int indent) {
    return j.dump(indent, ' ', false, nlohmann::json::error_handler_t::replace);
}

}  // namespace our::core
