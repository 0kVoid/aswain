#include "lyrics/Lyrics.hpp"

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <limits>
#include <regex>
#include <stdexcept>
#include <unordered_map>

namespace our::lyrics {

namespace {

std::string safeTruncate(std::string s, size_t maxBytes) {
    if (s.size() <= maxBytes) return s;
    size_t pos = maxBytes;
    while (pos > 0 && (static_cast<unsigned char>(s[pos]) & 0xC0) == 0x80) --pos;
    s.resize(pos);
    return s;
}

std::string trimAscii(std::string_view s) {
    size_t b = 0, e = s.size();
    while (b < e && (s[b] == ' ' || s[b] == '\t' || s[b] == '\r' || s[b] == '\n')) ++b;
    while (e > b && (s[e - 1] == ' ' || s[e - 1] == '\t' || s[e - 1] == '\r' || s[e - 1] == '\n')) --e;
    return std::string(s.substr(b, e - b));
}

bool isSpaceByte(char c) {
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\f' || c == '\v';
}

std::string stripPackaging(const std::string& title) {
    static const std::regex packaging(
        R"(\b(official|video|audio|lyrics?|visuali[sz]er|music video|hd|hq|4k|free\s*(download|dl)|out now|premiere|explicit|clean|prod\.?|produced by|remaster(ed)?|full song|extended)\b)",
        std::regex::icase);

    std::string out;
    out.reserve(title.size());
    size_t i = 0;
    while (i < title.size()) {
        const char c = title[i];
        if (c == '(' || c == '[' || c == '{') {
            size_t j = i + 1;
            while (j < title.size() && title[j] != ')' && title[j] != ']' && title[j] != '}') ++j;
            if (j < title.size()) {
                const std::string part = title.substr(i, j - i + 1);
                if (!std::regex_search(part, packaging)) out += part;
                i = j + 1;
                continue;
            }
        }
        out.push_back(c);
        ++i;
    }

    // Drop a " | channel tagline" tail.
    for (size_t k = 1; k + 1 < out.size(); ++k) {
        if (out[k] == '|' && isSpaceByte(out[k - 1]) && isSpaceByte(out[k + 1])) {
            size_t cut = k;
            while (cut > 0 && isSpaceByte(out[cut - 1])) --cut;
            out.resize(cut);
            break;
        }
    }
    // Drop a trailing " -".
    {
        size_t e = out.size();
        while (e > 0 && isSpaceByte(out[e - 1])) --e;
        if (e > 0 && out[e - 1] == '-') {
            const size_t k = e - 1;
            size_t m = k;
            while (m > 0 && isSpaceByte(out[m - 1])) --m;
            if (m < k) out.resize(m);
        }
    }
    return out;
}

std::string withoutFeature(const std::string& text) {
    static const std::regex bracketFeat(R"(\s*[([]\s*(feat\.?|ft\.?|featuring)\s[^)\]]*[)\]])", std::regex::icase);
    static const std::regex inlineFeat(R"(\s+(feat\.?|ft\.?|featuring)\s.*$)", std::regex::icase);
    std::string out = std::regex_replace(text, bracketFeat, "");
    out = std::regex_replace(out, inlineFeat, "");
    return trimAscii(out);
}

std::string tidy(const std::string& text) {
    std::string s = cleanLine(text);
    size_t b = 0, e = s.size();
    auto isQuote = [](char c) { return c == '"' || c == '\''; };
    while (b < e && isQuote(s[b])) ++b;
    while (e > b && isQuote(s[e - 1])) --e;
    return safeTruncate(trimAscii(std::string_view(s).substr(b, e - b)), kMaxName);
}

std::string toLowerAscii(std::string s) {
    for (char& c : s) {
        if (c >= 'A' && c <= 'Z') c = static_cast<char>(c - 'A' + 'a');
    }
    return s;
}

bool isDashAt(const std::string& s, size_t i, size_t& dashLen) {
    if (s[i] == '-') {
        dashLen = 1;
        return true;
    }
    if (i + 3 <= s.size() &&
        static_cast<unsigned char>(s[i]) == 0xE2 &&
        static_cast<unsigned char>(s[i + 1]) == 0x80 &&
        (static_cast<unsigned char>(s[i + 2]) == 0x93 ||
         static_cast<unsigned char>(s[i + 2]) == 0x94 ||
         static_cast<unsigned char>(s[i + 2]) == 0x95)) {
        dashLen = 3;
        return true;
    }
    return false;
}

// Mirrors /^(.+?)\s+[-–—―]\s+(.+)$/ : first whitespace-delimited dash split.
bool splitArtistTitle(const std::string& s, std::string& artist, std::string& title) {
    for (size_t i = 1; i < s.size(); ++i) {
        if (!isSpaceByte(s[i - 1])) continue;
        size_t dashLen = 0;
        if (!isDashAt(s, i, dashLen)) continue;
        size_t after = i + dashLen;
        if (after >= s.size() || !isSpaceByte(s[after])) continue;
        std::string left = trimAscii(std::string_view(s).substr(0, i));
        size_t r = after;
        while (r < s.size() && isSpaceByte(s[r])) ++r;
        std::string right = trimAscii(std::string_view(s).substr(r));
        if (left.empty() || right.empty()) continue;
        artist = left;
        title = right;
        return true;
    }
    return false;
}

std::string urlEncodeImpl(std::string_view value) {
    static const char* kHex = "0123456789ABCDEF";
    std::string out;
    out.reserve(value.size() * 3);
    for (unsigned char c : value) {
        if ((c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || (c >= '0' && c <= '9') ||
            c == '-' || c == '_' || c == '.' || c == '~') {
            out.push_back(static_cast<char>(c));
        } else {
            out.push_back('%');
            out.push_back(kHex[c >> 4]);
            out.push_back(kHex[c & 0x0F]);
        }
    }
    return out;
}

}  // namespace

std::string cleanLine(std::string_view text) {
    std::string out;
    out.reserve(text.size());
    bool pendingSpace = false;
    for (unsigned char uc : text) {
        char c = static_cast<char>(uc);
        if (isSpaceByte(c)) {
            pendingSpace = !out.empty();
            continue;
        }
        if (uc < 0x20 || uc == 0x7F) continue;
        if (pendingSpace) {
            out.push_back(' ');
            pendingSpace = false;
        }
        out.push_back(c);
    }
    while (!out.empty() && out.back() == ' ') out.pop_back();
    return safeTruncate(out, 500);
}

std::vector<LyricLine> parseLrc(std::string_view text) {
    static const std::regex stampRe(R"(^\[(\d{1,3}):(\d{1,2})(?:[.:](\d{1,3}))?\])");
    static const std::regex offsetRe(R"(^\s*\[offset:\s*([+-]?\d+)\s*\]\s*$)", std::regex::icase);

    std::vector<LyricLine> lines;
    double offsetSeconds = 0.0;
    const std::string_view clipped = text.substr(0, std::min(text.size(), kMaxLyrics));
    size_t pos = 0;
    while (pos <= clipped.size()) {
        size_t nl = clipped.find('\n', pos);
        std::string_view raw = clipped.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
        pos = (nl == std::string_view::npos) ? clipped.size() + 1 : nl + 1;

        std::string trimmed = trimAscii(raw);
        std::smatch om;
        if (std::regex_match(trimmed, om, offsetRe)) {
            try {
                offsetSeconds = std::stod(om[1].str()) / 1000.0;
            } catch (...) {
            }
            continue;
        }

        std::vector<double> stamps;
        std::string rest = trimmed;
        for (;;) {
            std::smatch m;
            if (!std::regex_search(rest, m, stampRe)) break;
            const int minutes = std::stoi(m[1].str());
            const int seconds = std::stoi(m[2].str());
            double fraction = 0.0;
            if (m[3].matched) {
                const std::string frac = m[3].str();
                double value = std::stod("0." + frac);
                fraction = value;
            }
            stamps.push_back(minutes * 60.0 + seconds + fraction);
            rest = m.suffix().str();
        }
        if (stamps.empty()) continue;
        const std::string words = cleanLine(rest);
        for (double t : stamps) {
            double time = t - offsetSeconds;
            if (time < 0.0) time = 0.0;
            time = std::round(time * 1000.0) / 1000.0;
            lines.push_back(LyricLine{time, words});
        }
    }
    std::stable_sort(lines.begin(), lines.end(), [](const LyricLine& a, const LyricLine& b) {
        return a.time < b.time;
    });
    return lines;
}

std::vector<std::string> plainLines(std::string_view text) {
    std::vector<std::string> out;
    const std::string_view clipped = text.substr(0, std::min(text.size(), kMaxLyrics));
    size_t pos = 0;
    while (pos <= clipped.size()) {
        size_t nl = clipped.find('\n', pos);
        std::string_view raw = clipped.substr(pos, nl == std::string_view::npos ? std::string_view::npos : nl - pos);
        if (!raw.empty() && raw.back() == '\r') raw.remove_suffix(1);
        pos = (nl == std::string_view::npos) ? clipped.size() + 1 : nl + 1;

        std::string line = cleanLine(raw);
        if (line.empty() && (out.empty() || out.back().empty())) continue;
        out.push_back(std::move(line));
    }
    while (!out.empty() && out.back().empty()) out.pop_back();
    return out;
}

std::vector<LyricsQuery> lyricsQueries(std::string_view title, std::string_view uploader) {
    std::vector<LyricsQuery> queries;
    auto add = [&](const std::string& artist, const std::string& track) {
        const std::string a = tidy(artist);
        const std::string t = tidy(track);
        if (a.empty() || t.empty()) return;
        const std::pair<std::string, std::string> candidates[2] = {
            {a, t},
            {withoutFeature(a), withoutFeature(t)},
        };
        for (const auto& [ca, ct] : candidates) {
            if (ca.empty() || ct.empty()) continue;
            const std::string la = toLowerAscii(ca);
            const std::string lt = toLowerAscii(ct);
            bool seen = false;
            for (const auto& q : queries) {
                if (toLowerAscii(q.artist) == la && toLowerAscii(q.track) == lt) {
                    seen = true;
                    break;
                }
            }
            if (!seen) queries.push_back(LyricsQuery{ca, ct});
        }
    };

    const std::string stripped = stripPackaging(std::string(title));
    std::string left, right;
    if (splitArtistTitle(stripped, left, right)) add(left, right);
    add(std::string(uploader), stripped);
    if (queries.size() > 4) queries.resize(4);
    return queries;
}

std::optional<LrclibRecord> readLrclibRecord(const nlohmann::json& value) {
    if (!value.is_object()) return std::nullopt;
    if (!value.contains("id") || !value["id"].is_number_integer()) return std::nullopt;
    long long id = 0;
    try {
        id = value["id"].get<long long>();
    } catch (...) {
        return std::nullopt;
    }
    if (id < 0) return std::nullopt;

    auto text = [&](const char* key, size_t max) -> std::string {
        if (!value.contains(key) || !value[key].is_string()) return {};
        return safeTruncate(value[key].get<std::string>(), max);
    };
    LrclibRecord r;
    r.id = id;
    r.trackName = cleanLine(text("trackName", kMaxName));
    r.artistName = cleanLine(text("artistName", kMaxName));
    double duration = 0.0;
    if (value.contains("duration") && value["duration"].is_number()) {
        duration = value["duration"].get<double>();
    }
    r.duration = (std::isfinite(duration) && duration > 0.0) ? duration : 0.0;
    r.instrumental = value.contains("instrumental") && value["instrumental"].is_boolean() && value["instrumental"].get<bool>();
    r.plainLyrics = text("plainLyrics", kMaxLyrics);
    r.syncedLyrics = text("syncedLyrics", kMaxLyrics);
    return r;
}

std::optional<Match> bestMatch(const std::vector<LrclibRecord>& records, double duration) {
    std::vector<const LrclibRecord*> usable;
    for (const auto& r : records) {
        if (r.instrumental || !r.syncedLyrics.empty() || !r.plainLyrics.empty()) usable.push_back(&r);
    }
    if (usable.empty()) return std::nullopt;
    if (duration <= 0.0) {
        for (const auto* r : usable) {
            if (!r->syncedLyrics.empty()) return Match{*r, true};
        }
        return Match{*usable.front(), false};
    }
    auto distance = [duration](const LrclibRecord* r) {
        return r->duration > 0.0 ? std::fabs(r->duration - duration) : std::numeric_limits<double>::infinity();
    };
    std::vector<const LrclibRecord*> sorted = usable;
    std::stable_sort(sorted.begin(), sorted.end(), [&](const LrclibRecord* a, const LrclibRecord* b) {
        return distance(a) < distance(b);
    });
    for (const auto* r : sorted) {
        if (!r->syncedLyrics.empty() && distance(r) <= kSyncedTolerance) return Match{*r, true};
    }
    for (const auto* r : sorted) {
        if (distance(r) <= kPlainTolerance) return Match{*r, false};
    }
    return std::nullopt;
}

std::string stripTimestamps(std::string_view text) {
    static const std::regex anyTag(R"(\[[^\]]*\])");
    return std::regex_replace(std::string(text), anyTag, "");
}

nlohmann::json buildState(const LrclibRecord& record, bool useTiming) {
    const nlohmann::json match = {
        {"artist", record.artistName},
        {"track", record.trackName},
        {"id", record.id},
    };
    if (record.instrumental) {
        return nlohmann::json{{"state", "instrumental"}, {"match", match}};
    }
    if (useTiming && !record.syncedLyrics.empty()) {
        const auto timed = parseLrc(record.syncedLyrics);
        if (!timed.empty()) {
            nlohmann::json lines = nlohmann::json::array();
            for (const auto& l : timed) lines.push_back({{"time", l.time}, {"text", l.text}});
            return nlohmann::json{{"state", "synced"}, {"lines", std::move(lines)}, {"match", match}};
        }
    }
    const std::string plainText = !record.plainLyrics.empty() ? record.plainLyrics : stripTimestamps(record.syncedLyrics);
    auto plain = plainLines(plainText);
    if (!plain.empty()) {
        return nlohmann::json{{"state", "plain"}, {"lines", plain}, {"match", match}};
    }
    return nlohmann::json{{"state", "none"}};
}

Lookup lookUpLyrics(
    const std::string& title,
    const std::string& uploader,
    double duration,
    const FetchFn& fetch) {
    static const std::string kApi = "https://lrclib.net/api";
    auto queries = lyricsQueries(title, uploader);
    Lookup out;
    if (queries.empty()) return out;
    out.hasSearched = true;
    out.searched = queries.front();

    int requests = 0;
    auto ask = [&](const std::string& path, const std::vector<std::pair<std::string, std::string>>& params) -> nlohmann::json {
        ++requests;
        std::string url = kApi + "/" + path + "?";
        bool first = true;
        for (const auto& [k, v] : params) {
            if (!first) url += "&";
            first = false;
            url += urlEncodeImpl(k) + "=" + urlEncodeImpl(v);
        }
        int status = 0;
        std::string body;
        if (!fetch(url, status, body)) {
            throw std::runtime_error("LRCLIB unreachable");
        }
        if (status != 200) return nlohmann::json();
        try {
            return nlohmann::json::parse(body);
        } catch (...) {
            return nlohmann::json();
        }
    };

    const size_t exactCount = std::min<size_t>(2, queries.size());
    for (size_t i = 0; i < exactCount; ++i) {
        const auto& q = queries[i];
        std::vector<std::pair<std::string, std::string>> params = {
            {"artist_name", q.artist},
            {"track_name", q.track},
        };
        if (duration > 0.0) {
            char buf[32];
            std::snprintf(buf, sizeof(buf), "%.0f", duration);
            params.emplace_back("duration", buf);
        }
        nlohmann::json resp = ask("get", params);
        if (resp.is_object()) {
            if (auto rec = readLrclibRecord(resp)) {
                if (rec->instrumental || !rec->syncedLyrics.empty() || !rec->plainLyrics.empty()) {
                    out.record = *rec;
                    out.synced = true;
                    out.searched = q;
                    return out;
                }
            }
        }
    }

    for (const auto& q : queries) {
        if (requests >= 4) break;
        nlohmann::json resp = ask("search", {{"track_name", q.track}, {"artist_name", q.artist}});
        std::vector<LrclibRecord> records;
        if (resp.is_array()) {
            const size_t limit = std::min<size_t>(20, resp.size());
            for (size_t i = 0; i < limit; ++i) {
                if (auto rec = readLrclibRecord(resp[i])) records.push_back(std::move(*rec));
            }
        }
        if (auto best = bestMatch(records, duration)) {
            out.record = best->record;
            out.synced = best->synced;
            out.searched = q;
            return out;
        }
    }
    return out;
}

std::string urlEncode(std::string_view value) {
    return urlEncodeImpl(value);
}

}  // namespace our::lyrics
