#pragma once

#include <nlohmann/json.hpp>

#include <functional>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

namespace our::lyrics {

struct LyricLine {
    double time = 0.0;
    std::string text;
};

struct LyricsQuery {
    std::string artist;
    std::string track;
};

struct LrclibRecord {
    long long id = 0;
    std::string trackName;
    std::string artistName;
    double duration = 0.0;
    bool instrumental = false;
    std::string plainLyrics;
    std::string syncedLyrics;
};

constexpr size_t kMaxLyrics = 100000;
constexpr size_t kMaxName = 300;
constexpr double kSyncedTolerance = 5.0;
constexpr double kPlainTolerance = 30.0;

// Text cleanup: control characters out, whitespace collapsed, trimmed, length capped.
std::string cleanLine(std::string_view text);

// LRC parsing: `[mm:ss]`, `[mm:ss.x]`, `[mm:ss.xx]`, `[mm:ss.xxx]`, multiple stamps per line,
// `[offset:ms]` applied (positive brings lyrics earlier), metadata tags skipped.
std::vector<LyricLine> parseLrc(std::string_view text);

// Untimed lyrics as lines, blank runs collapsed to one and trailing blanks removed.
std::vector<std::string> plainLines(std::string_view text);

// Candidate LRCLIB lookups, most likely first, without duplicates (max 4).
std::vector<LyricsQuery> lyricsQueries(std::string_view title, std::string_view uploader);

std::optional<LrclibRecord> readLrclibRecord(const nlohmann::json& value);

struct Match {
    LrclibRecord record;
    bool synced = false;
};

std::optional<Match> bestMatch(const std::vector<LrclibRecord>& records, double duration);

std::string stripTimestamps(std::string_view text);

// Base pane state from a matched record: `synced`, `plain`, `instrumental` or `none`.
nlohmann::json buildState(const LrclibRecord& record, bool useTiming);

using FetchFn = std::function<bool(const std::string& url, int& status, std::string& body)>;

struct Lookup {
    std::optional<LrclibRecord> record;
    bool synced = false;
    bool hasSearched = false;
    LyricsQuery searched;
};

// Network-backed lookup over `/api/get` then `/api/search`. Throws std::runtime_error when
// LRCLIB cannot be reached at all.
Lookup lookUpLyrics(
    const std::string& title,
    const std::string& uploader,
    double duration,
    const FetchFn& fetch);

std::string urlEncode(std::string_view value);

}  // namespace our::lyrics
