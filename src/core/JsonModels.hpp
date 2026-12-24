#pragma once

#include "core/Models.hpp"

#include <nlohmann/json_fwd.hpp>

#include <optional>
#include <string_view>
#include <vector>

namespace our::core {

[[nodiscard]] User parseUserJson(const nlohmann::json& j);
[[nodiscard]] Track parseTrackJson(const nlohmann::json& j);
[[nodiscard]] Comment parseCommentJson(const nlohmann::json& j);
[[nodiscard]] CommentCollection parseCommentsJson(const nlohmann::json& j);
[[nodiscard]] Playlist parsePlaylistJson(const nlohmann::json& j);
[[nodiscard]] std::vector<MixSection> parseMixedSelectionsJson(const nlohmann::json& j);
[[nodiscard]] FeedCollection parseStreamJson(const nlohmann::json& j);
[[nodiscard]] FeedCollection parseCollectionJson(const nlohmann::json& j, std::string_view kindHint = {});
[[nodiscard]] FeedCollection parseChartsJson(const nlohmann::json& j);
[[nodiscard]] WaveformData parseWaveformJson(const nlohmann::json& j, int targetBars = 120);

[[nodiscard]] nlohmann::json trackToJson(const Track& track);
[[nodiscard]] nlohmann::json trackToStorageJson(const Track& track);
[[nodiscard]] nlohmann::json commentToJson(const Comment& comment);
[[nodiscard]] nlohmann::json userToJson(const User& user);
[[nodiscard]] nlohmann::json playlistToJson(const Playlist& playlist, bool includeTracks = true);
[[nodiscard]] nlohmann::json mixSectionToJson(const MixSection& section);
[[nodiscard]] std::string safeJsonDump(const nlohmann::json& j, int indent = -1);

}  // namespace our::core
