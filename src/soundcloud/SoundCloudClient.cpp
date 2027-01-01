#include "soundcloud/SoundCloudClient.hpp"

#include "core/JsonModels.hpp"
#include "soundcloud/HlsParser.hpp"
#include "soundcloud/RuBypassProxy.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <chrono>
#include <deque>
#include <fstream>
#include <random>
#include <regex>

namespace our::soundcloud {

namespace {

constexpr std::string_view kApiBase = "https://api-v2.soundcloud.com";

std::vector<std::string> extractAssetScriptUrls(const std::string& html) {
    std::vector<std::string> urls;
    const std::regex re(R"(https://a-v2\.sndcdn\.com/assets/[^"'\s]+\.js)");
    for (std::sregex_iterator it(html.begin(), html.end(), re), end; it != end; ++it) {
        urls.push_back(it->str());
    }
    return urls;
}

std::string extractClientIdFromJs(const std::string& js) {
    const std::regex re(R"RE(client_id\s*:\s*"([a-zA-Z0-9]{20,40})")RE");
    std::smatch m;
    if (std::regex_search(js, m, re) && m.size() > 1) {
        return m[1].str();
    }
    return {};
}

std::string extractAppVersion(const std::string& html) {
    const std::regex re(R"RE(__sc_version="([0-9]{6,14})")RE");
    std::smatch m;
    if (std::regex_search(html, m, re) && m.size() > 1) {
        return m[1].str();
    }
    return {};
}

int base64UrlValue(char c) {
    if (c >= 'A' && c <= 'Z') return c - 'A';
    if (c >= 'a' && c <= 'z') return c - 'a' + 26;
    if (c >= '0' && c <= '9') return c - '0' + 52;
    if (c == '-' || c == '+') return 62;
    if (c == '_' || c == '/') return 63;
    return -1;
}

std::string base64UrlDecode(std::string_view in) {
    std::string out;
    out.reserve(in.size() * 3 / 4);
    int val = 0;
    int bits = 0;
    for (char c : in) {
        if (c == '=') break;
        const int d = base64UrlValue(c);
        if (d < 0) continue;
        val = (val << 6) | d;
        bits += 6;
        if (bits >= 8) {
            bits -= 8;
            out.push_back(static_cast<char>((val >> bits) & 0xFF));
        }
    }
    return out;
}

struct JwtClaims {
    int64_t exp = 0;
    std::string clientId;
};

JwtClaims parseJwtClaims(std::string_view token) {
    JwtClaims out;
    const size_t first = token.find('.');
    if (first == std::string_view::npos) return out;
    const size_t second = token.find('.', first + 1);
    if (second == std::string_view::npos || second <= first + 1) return out;
    const std::string payload = base64UrlDecode(token.substr(first + 1, second - first - 1));
    if (payload.empty()) return out;
    try {
        const auto j = nlohmann::json::parse(payload);
        if (!j.is_object()) return out;
        if (j.contains("exp")) {
            if (j["exp"].is_number_integer()) {
                out.exp = j["exp"].get<int64_t>();
            } else if (j["exp"].is_number()) {
                out.exp = static_cast<int64_t>(j["exp"].get<double>());
            }
        }
        if (j.contains("client_id") && j["client_id"].is_string()) {
            out.clientId = j["client_id"].get<std::string>();
        }
    } catch (...) {
    }
    return out;
}

std::string toLowerUtf8Copy(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    size_t i = 0;
    while (i < sv.size()) {
        const unsigned char b = static_cast<unsigned char>(sv[i]);
        if (b < 0x80) {
            out.push_back(static_cast<char>(std::tolower(b)));
            ++i;
            continue;
        }
        if (b == 0xD0 && i + 1 < sv.size()) {
            const unsigned char b2 = static_cast<unsigned char>(sv[i + 1]);
            if (b2 == 0x81) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(0x91));
                i += 2;
                continue;
            }
            if (b2 >= 0x90 && b2 <= 0x9F) {
                out.push_back(static_cast<char>(0xD0));
                out.push_back(static_cast<char>(b2 + 0x20));
                i += 2;
                continue;
            }
            if (b2 >= 0xA0 && b2 <= 0xAF) {
                out.push_back(static_cast<char>(0xD1));
                out.push_back(static_cast<char>(b2 - 0x20));
                i += 2;
                continue;
            }
        }
        out.push_back(static_cast<char>(b));
        ++i;
    }
    return out;
}

bool containsCyrillicScript(std::string_view sv) {
    for (size_t i = 0; i + 1 < sv.size(); ++i) {
        const unsigned char b = static_cast<unsigned char>(sv[i]);
        const unsigned char b2 = static_cast<unsigned char>(sv[i + 1]);
        if ((b == 0xD0 || b == 0xD1) && b2 >= 0x80 && b2 <= 0xBF) {
            return true;
        }
    }
    return false;
}

bool containsForeignNonEuroScript(std::string_view sv) {
    size_t i = 0;
    while (i < sv.size()) {
        const unsigned char b0 = static_cast<unsigned char>(sv[i]);
        if (b0 < 0x80) {
            ++i;
            continue;
        }
        uint32_t cp = 0;
        size_t len = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < sv.size()) {
            cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(sv[i + 1]) & 0x3F);
            len = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < sv.size()) {
            cp = ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(sv[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(sv[i + 2]) & 0x3F);
            len = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < sv.size()) {
            len = 4;
        }
        if ((cp >= 0x0590 && cp <= 0x08FF) ||   // Hebrew, Arabic, Syriac, Thaana
            (cp >= 0x0900 && cp <= 0x109F) ||   // Indic, Thai, Tibetan, Myanmar
            (cp >= 0x3040 && cp <= 0x30FF) ||   // Hiragana, Katakana
            (cp >= 0x4E00 && cp <= 0x9FFF) ||   // CJK
            (cp >= 0xAC00 && cp <= 0xD7AF)) {   // Hangul
            return true;
        }
        i += len;
    }
    return false;
}

std::string stripSymbolsKeepWordsUtf8(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    size_t i = 0;
    while (i < sv.size()) {
        const unsigned char b0 = static_cast<unsigned char>(sv[i]);
        if (b0 < 0x80) {
            if (std::isalnum(b0) || b0 == ' ' || b0 == '-' || b0 == '\'') {
                out.push_back(static_cast<char>(b0));
            } else {
                out.push_back(' ');
            }
            ++i;
            continue;
        }
        uint32_t cp = 0;
        size_t len = 1;
        if ((b0 & 0xE0) == 0xC0 && i + 1 < sv.size()) {
            cp = ((b0 & 0x1F) << 6) | (static_cast<unsigned char>(sv[i + 1]) & 0x3F);
            len = 2;
        } else if ((b0 & 0xF0) == 0xE0 && i + 2 < sv.size()) {
            cp = ((b0 & 0x0F) << 12) | ((static_cast<unsigned char>(sv[i + 1]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(sv[i + 2]) & 0x3F);
            len = 3;
        } else if ((b0 & 0xF8) == 0xF0 && i + 3 < sv.size()) {
            cp = ((b0 & 0x07) << 18) | ((static_cast<unsigned char>(sv[i + 1]) & 0x3F) << 12) |
                 ((static_cast<unsigned char>(sv[i + 2]) & 0x3F) << 6) |
                 (static_cast<unsigned char>(sv[i + 3]) & 0x3F);
            len = 4;
        }
        if (cp == 0x2013 || cp == 0x2014) {
            out.append(" - ");
        } else if ((cp >= 0x00C0 && cp <= 0x02AF) || (cp >= 0x0400 && cp <= 0x04FF)) {
            out.append(sv.substr(i, len));
        } else if (!out.empty() && out.back() != ' ') {
            out.push_back(' ');
        }
        i += len;
    }
    return out;
}

std::string stripNoiseBracketsAndTagsForMix(std::string_view input) {
    std::string s;
    s.reserve(input.size());
    size_t i = 0;
    while (i < input.size()) {
        if (input[i] == '(' || input[i] == '[') {
            const char close = (input[i] == '(') ? ')' : ']';
            const size_t end = input.find(close, i + 1);
            if (end != std::string_view::npos) {
                i = end + 1;
                s.push_back(' ');
                continue;
            }
        }
        s.push_back(input[i]);
        ++i;
    }
    s = stripSymbolsKeepWordsUtf8(s);
    std::string lower = toLowerUtf8Copy(s);
    static const char* kMixSpam[] = {
        "bass boosted", "bass boost", "slowed", "reverb", "sped up", "speed up",
        "nightcore", "prod.", "prod ", "feat.", "feat ", "ft.", "reupload",
        "перезалив", "пробная", "прям в ск", "хилого", "ориг", "слив", "фулл"
    };
    for (const char* m : kMixSpam) {
        for (;;) {
            const size_t pos = lower.find(m);
            if (pos == std::string::npos) break;
            lower.replace(pos, std::strlen(m), " ");
        }
    }
    // Trim & collapse spaces
    std::string out;
    bool inSp = true;
    for (unsigned char ch : lower) {
        if (std::isspace(ch)) {
            if (!inSp) {
                out.push_back(' ');
                inSp = true;
            }
        } else {
            out.push_back(static_cast<char>(ch));
            inSp = false;
        }
    }
    if (!out.empty() && out.back() == ' ') out.pop_back();
    while (!out.empty() && out.front() == '-') {
        out.erase(out.begin());
        if (!out.empty() && out.front() == ' ') out.erase(out.begin());
    }
    while (!out.empty() && out.back() == '-') {
        out.pop_back();
        if (!out.empty() && out.back() == ' ') out.pop_back();
    }
    return out;
}

std::string compactAlnumLowerUtf8(std::string_view input) {
    const std::string lower = toLowerUtf8Copy(input);
    std::string compact;
    compact.reserve(lower.size());
    size_t i = 0;
    while (i < lower.size()) {
        const unsigned char b = static_cast<unsigned char>(lower[i]);
        if (b < 0x80) {
            if (std::isalnum(b)) compact.push_back(static_cast<char>(b));
            ++i;
            continue;
        }
        if ((b == 0xD0 || b == 0xD1) && i + 1 < lower.size()) {
            compact.push_back(static_cast<char>(b));
            compact.push_back(static_cast<char>(lower[i + 1]));
            i += 2;
            continue;
        }
        ++i;
    }
    return compact;
}

std::string normalizedSongDedupKey(const core::Track& t) {
    std::string clean = stripNoiseBracketsAndTagsForMix(t.title);
    const size_t dash = clean.find(" - ");
    std::string songPart = (dash != std::string::npos && dash + 3 < clean.size())
        ? clean.substr(dash + 3)
        : clean;
    return compactAlnumLowerUtf8(songPart);
}

bool isGenericArtistStopWord(std::string_view compactTok) {
    static constexpr std::string_view kStop[] = {
        "music", "official", "records", "record", "audio", "sound", "prod", "remix",
        "mix", "version", "edit", "cover", "bass", "slowed", "reverb", "spedup",
        "speedup", "nightcore", "live", "instrumental", "karaoke", "музыка", "трек", "песня"
    };
    for (std::string_view sw : kStop) {
        if (compactTok == sw) return true;
    }
    return false;
}

bool isVersionSuffixText(std::string_view trimmedLower) {
    static constexpr std::string_view kSuffix[] = {
        "remix", "edit", "mix", "version", "slowed", "reverb", "cover", "live",
        "acoustic", "instrumental", "sped up", "speed up", "nightcore", "demo",
        "intro", "outro", "ремикс", "версия"
    };
    for (std::string_view sx : kSuffix) {
        if (trimmedLower == sx || trimmedLower.rfind(sx, 0) == 0) {
            return true;
        }
    }
    return false;
}

void pushSplitArtistCredits(std::string_view raw, std::vector<std::string>& out, std::unordered_set<std::string>& seen) {
    const std::string full = compactAlnumLowerUtf8(raw);
    auto addTok = [&](std::string tok) {
        if (tok.size() >= 3 && !isGenericArtistStopWord(tok) && seen.insert(tok).second) {
            out.push_back(std::move(tok));
        }
    };
    if (full.size() >= 3 && raw.find(',') == std::string_view::npos &&
        raw.find('&') == std::string_view::npos && raw.find('|') == std::string_view::npos) {
        addTok(full);
    }

    std::string norm = toLowerUtf8Copy(raw);
    for (const std::string_view sep : {" feat.", " feat ", " ft.", " ft ", " with ", " vs.", " vs ", " x ", " и "}) {
        size_t pos = 0;
        while ((pos = norm.find(sep, pos)) != std::string::npos) {
            norm.replace(pos, sep.size(), ",");
        }
    }
    size_t start = 0;
    while (start < norm.size()) {
        size_t end = norm.find_first_of(",&|/+", start);
        if (end == std::string::npos) end = norm.size();
        std::string segCompact = compactAlnumLowerUtf8(std::string_view(norm).substr(start, end - start));
        addTok(std::move(segCompact));
        start = end + 1;
    }
}

std::vector<std::string> extractEffectiveArtistKeys(const core::Track& t) {
    std::vector<std::string> keys;
    std::unordered_set<std::string> seen;

    if (!t.artistName.empty()) {
        std::string fullName = compactAlnumLowerUtf8(t.artistName);
        if (!fullName.empty() && seen.insert(fullName).second) {
            keys.push_back(std::move(fullName));
        }
        pushSplitArtistCredits(t.artistName, keys, seen);
    }

    // Parse "Artist1, Artist2 - Song Title" from SoundCloud fan/label uploads
    if (!t.title.empty()) {
        std::string titleDash = stripSymbolsKeepWordsUtf8(t.title);
        std::string titleLower = toLowerUtf8Copy(titleDash);
        const size_t dash = titleLower.find(" - ");
        if (dash != std::string::npos && dash > 1 && dash + 3 < titleLower.size()) {
            std::string_view leftView = std::string_view(titleLower).substr(0, dash);
            std::string_view rightView = std::string_view(titleLower).substr(dash + 3);
            while (!rightView.empty() && std::isspace(static_cast<unsigned char>(rightView.front()))) {
                rightView.remove_prefix(1);
            }
            while (!leftView.empty() && std::isspace(static_cast<unsigned char>(leftView.front()))) {
                leftView.remove_prefix(1);
            }
            const bool startsWithTrackNum = !leftView.empty() && leftView.size() <= 3 &&
                std::all_of(leftView.begin(), leftView.end(), [](unsigned char c) { return std::isdigit(c) != 0; });
            if (!startsWithTrackNum && !leftView.empty() && !isVersionSuffixText(rightView)) {
                pushSplitArtistCredits(leftView, keys, seen);
            }
        }

        // Also inspect inline "(feat. X)" / "ft. X" credits anywhere in the title
        std::string rawLower = toLowerUtf8Copy(t.title);
        for (const std::string_view cue : {"feat.", "feat ", "ft.", "ft "}) {
            const size_t p = rawLower.find(cue);
            if (p != std::string::npos) {
                size_t end = rawLower.find_first_of(")]|-", p + cue.size());
                if (end == std::string::npos) end = rawLower.size();
                pushSplitArtistCredits(std::string_view(rawLower).substr(p + cue.size(), end - (p + cue.size())), keys, seen);
            }
        }
    }

    if (t.artistId > 0) {
        std::string idKey = "id:" + std::to_string(t.artistId);
        if (seen.insert(idKey).second) {
            keys.push_back(std::move(idKey));
        }
    }
    return keys;
}

std::string extractCleanMixQuery(std::string_view title, std::string_view artist) {
    std::string clean = stripNoiseBracketsAndTagsForMix(title);
    const size_t dash = clean.find(" - ");
    if (dash != std::string::npos && dash + 3 < clean.size()) {
        std::string left = clean.substr(0, dash);
        std::string right = clean.substr(dash + 3);
        if (!right.empty()) {
            return (!left.empty() && left != toLowerUtf8Copy(artist)) ? (left + " " + right) : right;
        }
    }
    return clean;
}

bool isNoisyMixCandidate(const core::Track& t,
                          bool allowSlowedReverb = false,
                          bool allowNightcoreSped = false,
                          bool allowRemix = true,
                          bool allowExtended = false) {
    if (t.durationMs > 0 && (t.durationMs < 45000 || (!allowExtended && t.durationMs > 510000))) {
        return true;  // Filter snippets (<45s) and long DJ mixes/podcasts (>8.5m) unless seed is extended
    }
    const std::string lower = toLowerUtf8Copy(t.title + " " + t.tagList);
    static const char* kJunk[] = {
        "type beat", "free beat", "instrumental only", "karaoke", "podcast", "interview",
        "reaction", "full album", "full mixtape", "8d audio", "earrape", "bassboost", "bass boost",
        "reupload", "подкаст", "интервью", "караоке", "минус ", "реакция", "перезалив", "слив"
    };
    for (const char* j : kJunk) {
        if (lower.find(j) != std::string::npos) return true;
    }
    if (!allowSlowedReverb && (lower.find("slowed") != std::string::npos || lower.find("chopped") != std::string::npos)) {
        return true;
    }
    if (!allowNightcoreSped && (lower.find("sped up") != std::string::npos || lower.find("speed up") != std::string::npos ||
                                lower.find("nightcore") != std::string::npos)) {
        return true;
    }
    if (!allowRemix && lower.find("mashup") != std::string::npos) {
        return true;
    }
    return false;
}

std::string classifyGenreFamily(std::string_view genre) {
    const std::string g = toLowerUtf8Copy(genre);
    if (g.empty()) return "";
    if (g.find("hip-hop") != std::string::npos || g.find("hip hop") != std::string::npos ||
        g.find("rap") != std::string::npos || g.find("trap") != std::string::npos ||
        g.find("drill") != std::string::npos || g.find("phonk") != std::string::npos ||
        g.find("plugg") != std::string::npos || g.find("rage") != std::string::npos ||
        g.find("cloud") != std::string::npos || g.find("grime") != std::string::npos ||
        g.find("рэп") != std::string::npos || g.find("хип") != std::string::npos) {
        return "hiphop";
    }
    if (g.find("rock") != std::string::npos || g.find("metal") != std::string::npos ||
        g.find("punk") != std::string::npos || g.find("grunge") != std::string::npos ||
        g.find("alternative") != std::string::npos || g.find("indie") != std::string::npos ||
        g.find("emo") != std::string::npos || g.find("shoegaze") != std::string::npos ||
        g.find("рок") != std::string::npos) {
        return "rock";
    }
    if (g.find("electronic") != std::string::npos || g.find("edm") != std::string::npos ||
        g.find("house") != std::string::npos || g.find("techno") != std::string::npos ||
        g.find("trance") != std::string::npos || g.find("drum & bass") != std::string::npos ||
        g.find("dnb") != std::string::npos || g.find("dubstep") != std::string::npos ||
        g.find("synthwave") != std::string::npos || g.find("hardstyle") != std::string::npos ||
        g.find("dance") != std::string::npos || g.find("hyperpop") != std::string::npos) {
        return "electronic";
    }
    if (g.find("pop") != std::string::npos || g.find("r&b") != std::string::npos ||
        g.find("rnb") != std::string::npos || g.find("soul") != std::string::npos ||
        g.find("поп") != std::string::npos) {
        return "pop";
    }
    if (g.find("ambient") != std::string::npos || g.find("classical") != std::string::npos ||
        g.find("jazz") != std::string::npos || g.find("folk") != std::string::npos ||
        g.find("lo-fi") != std::string::npos || g.find("lofi") != std::string::npos ||
        g.find("acoustic") != std::string::npos) {
        return "calm";
    }
    return g;
}

std::string classifySubgenre(std::string_view combinedLower) {
    struct SubRule { const char* needle; const char* tag; };
    static const SubRule kRules[] = {
        {"drift phonk", "phonk"}, {"phonk", "phonk"}, {"фонк", "phonk"}, {"memphis", "phonk"},
        {"pluggnb", "plugg"}, {"plugg", "plugg"}, {"plug", "plugg"},
        {"rage", "rage_trap"}, {"opium", "rage_trap"}, {"playboi", "rage_trap"},
        {"hyperpop", "hyperpop"}, {"glitchcore", "hyperpop"}, {"digicore", "hyperpop"},
        {"uk drill", "drill"}, {"drill", "drill"}, {"дрилл", "drill"},
        {"cloud rap", "cloud_rap"}, {"cloud", "cloud_rap"},
        {"emo rap", "emo_rap"}, {"sad rap", "emo_rap"},
        {"boom bap", "boombap"}, {"old school", "boombap"},
        {"trap", "trap"}, {"трэп", "trap"},
        {"post-punk", "postpunk"}, {"post punk", "postpunk"}, {"пост-панк", "postpunk"}, {"постпанк", "postpunk"}, {"coldwave", "postpunk"},
        {"shoegaze", "shoegaze"}, {"dream pop", "dreampop"},
        {"witch house", "witchhouse"}, {"witchhouse", "witchhouse"},
        {"synthwave", "synthwave"}, {"retrowave", "synthwave"}, {"darksynth", "synthwave"},
        {"drum & bass", "dnb"}, {"drum and bass", "dnb"}, {"liquid dnb", "dnb"}, {"jungle", "dnb"}, {"dnb", "dnb"},
        {"hardstyle", "hardstyle"}, {"rawstyle", "hardstyle"}, {"gabber", "hardstyle"},
        {"deep house", "deephouse"}, {"tech house", "techhouse"}, {"slap house", "house"}, {"house", "house"},
        {"techno", "techno"}, {"техно", "techno"}, {"industrial", "industrial"},
        {"trance", "trance"}, {"dubstep", "dubstep"}, {"riddim", "dubstep"}, {"jersey club", "jersey"},
        {"breakcore", "breakcore"}, {"ambient", "ambient"}, {"lo-fi", "lofi"}, {"lofi", "lofi"},
        {"r&b", "rnb"}, {"rnb", "rnb"}, {"soul", "rnb"}, {"indie", "indie"},
        {"metal", "metal"}, {"метал", "metal"}, {"punk", "punk"}, {"панк", "punk"}, {"rock", "rock"}, {"рок", "rock"},
        {"pop", "pop"}, {"поп", "pop"}, {"hip-hop", "hiphop"}, {"hip hop", "hiphop"}, {"rap", "rap"}, {"рэп", "rap"}
    };
    for (const auto& r : kRules) {
        if (combinedLower.find(r.needle) != std::string_view::npos) {
            return r.tag;
        }
    }
    return "";
}

std::vector<std::string> extractTrackStyleTokens(const core::Track& t) {
    std::vector<std::string> tokens;
    std::unordered_set<std::string> seen;
    auto pushTok = [&](std::string_view raw) {
        std::string clean = toLowerUtf8Copy(raw);
        while (!clean.empty() && (clean.front() == ' ' || clean.front() == '"' || clean.front() == '#' || clean.front() == ',')) {
            clean.erase(clean.begin());
        }
        while (!clean.empty() && (clean.back() == ' ' || clean.back() == '"' || clean.back() == ',')) {
            clean.pop_back();
        }
        if (clean.size() < 3 || clean.size() > 28) return;
        static const char* kStop[] = {
            "music", "soundcloud", "audio", "track", "song", "free", "download", "new", "official",
            "remix", "2020", "2021", "2022", "2023", "2024", "2025", "2026", "prod", "feat", "музыка", "трек", "песня"
        };
        for (const char* sw : kStop) {
            if (clean == sw) return;
        }
        if (clean.find("http") != std::string::npos || clean.find(".com") != std::string::npos || clean[0] == '@') return;
        if (seen.insert(clean).second) {
            tokens.push_back(std::move(clean));
        }
    };

    // Parse quoted phrases + unquoted tokens from SoundCloud tag_list
    size_t i = 0;
    const std::string& tl = t.tagList;
    while (i < tl.size()) {
        while (i < tl.size() && std::isspace(static_cast<unsigned char>(tl[i]))) ++i;
        if (i >= tl.size()) break;
        if (tl[i] == '"') {
            const size_t endQ = tl.find('"', i + 1);
            if (endQ != std::string::npos) {
                pushTok(std::string_view(tl).substr(i + 1, endQ - i - 1));
                i = endQ + 1;
                continue;
            }
        }
        size_t endW = i;
        while (endW < tl.size() && !std::isspace(static_cast<unsigned char>(tl[endW]))) ++endW;
        pushTok(std::string_view(tl).substr(i, endW - i));
        i = endW;
    }

    if (!t.genre.empty() && t.genre.size() <= 36) {
        pushTok(t.genre);
    }
    const std::string combined = toLowerUtf8Copy(t.genre + " " + t.tagList + " " + t.title);
    const std::string sub = classifySubgenre(combined);
    if (!sub.empty()) {
        pushTok("sub:" + sub);
    }
    const std::string fam = classifyGenreFamily(t.genre);
    if (!fam.empty()) {
        pushTok("fam:" + fam);
    }
    return tokens;
}

struct TasteCentroid {
    std::unordered_map<std::string, double> tagWeights;
    std::unordered_map<std::string, double> subgenreWeights;
    std::unordered_map<std::string, double> familyWeights;
    std::unordered_set<int64_t> seedIds;
    std::unordered_set<std::string> seedArtistKeys;
    double cyrillicAffinity = 0.0;
    double nonEuroAffinity = 0.0;
    double avgDurationMs = 175000.0;
    bool wantsSlowed = false;
    bool wantsSped = false;
    bool wantsExtended = false;
    bool hasDuration = false;
};

TasteCentroid buildCentroidFromTracks(const std::vector<std::pair<core::Track, double>>& weightedTracks) {
    TasteCentroid c;
    double totalWeight = 0.0;
    double cyrSum = 0.0;
    double nonEuroSum = 0.0;
    double durWeightedSum = 0.0;
    double durWeightTotal = 0.0;
    for (const auto& [tr, w] : weightedTracks) {
        if (tr.id <= 0 || w <= 0.0) continue;
        c.seedIds.insert(tr.id);
        totalWeight += w;
        const std::string lower = toLowerUtf8Copy(tr.title + " " + tr.tagList);
        if (lower.find("slowed") != std::string::npos || lower.find("chopped") != std::string::npos) c.wantsSlowed = true;
        if (lower.find("sped up") != std::string::npos || lower.find("speed up") != std::string::npos ||
            lower.find("nightcore") != std::string::npos) c.wantsSped = true;
        if (tr.durationMs > 510000) c.wantsExtended = true;
        if (containsCyrillicScript(tr.title) || containsCyrillicScript(tr.artistName) || containsCyrillicScript(tr.tagList)) {
            cyrSum += w;
        }
        if (containsForeignNonEuroScript(tr.title) || containsForeignNonEuroScript(tr.artistName)) {
            nonEuroSum += w;
        }
        if (tr.durationMs > 30000) {
            durWeightedSum += static_cast<double>(tr.durationMs) * w;
            durWeightTotal += w;
        }
        for (const std::string& ak : extractEffectiveArtistKeys(tr)) {
            if (!ak.empty()) c.seedArtistKeys.insert(ak);
        }
        const auto toks = extractTrackStyleTokens(tr);
        for (const auto& tok : toks) {
            if (tok.rfind("sub:", 0) == 0) {
                c.subgenreWeights[tok.substr(4)] += w;
            } else if (tok.rfind("fam:", 0) == 0) {
                c.familyWeights[tok.substr(4)] += w;
            } else {
                c.tagWeights[tok] += w;
            }
        }
        const std::string fam = classifyGenreFamily(tr.genre.empty() ? tr.tagList : tr.genre);
        if (!fam.empty()) c.familyWeights[fam] += w * 0.7;
    }
    if (totalWeight > 0.0) {
        c.cyrillicAffinity = cyrSum / totalWeight;
        c.nonEuroAffinity = nonEuroSum / totalWeight;
        // Normalize weights relative to dominant weight so multi-seed centroids compare evenly
        for (auto& kv : c.tagWeights) kv.second /= totalWeight;
        for (auto& kv : c.subgenreWeights) kv.second /= totalWeight;
        for (auto& kv : c.familyWeights) kv.second /= totalWeight;
    }
    if (durWeightTotal > 0.0) {
        c.avgDurationMs = durWeightedSum / durWeightTotal;
        c.hasDuration = true;
    }
    return c;
}

double scoreCandidateAgainstCentroid(const core::Track& t,
                                     const TasteCentroid& centroid,
                                     int coOccurrenceCount,
                                     double collabRankBonus,
                                     double seedArtistAdjust = -10.0) {
    if (t.id <= 0 || !t.isPlayable()) return -1000.0;
    if (isNoisyMixCandidate(t, centroid.wantsSlowed, centroid.wantsSped, true, centroid.wantsExtended)) {
        return -1000.0;
    }

    double score = collabRankBonus;
    // Strongest signal: track recommended by multiple distinct seeds/hubs
    if (coOccurrenceCount >= 2) {
        score += 30.0 * static_cast<double>(std::min(4, coOccurrenceCount - 1));
    }

    // Tag & Subgenre Cosine-like Overlap
    const auto toks = extractTrackStyleTokens(t);
    double tagScore = 0.0;
    double subScore = 0.0;
    std::string candFam;
    for (const auto& tok : toks) {
        if (tok.rfind("sub:", 0) == 0) {
            const std::string sub = tok.substr(4);
            auto it = centroid.subgenreWeights.find(sub);
            if (it != centroid.subgenreWeights.end()) {
                subScore = std::max(subScore, 34.0 * it->second);
            }
        } else if (tok.rfind("fam:", 0) == 0) {
            candFam = tok.substr(4);
        } else {
            auto it = centroid.tagWeights.find(tok);
            if (it != centroid.tagWeights.end()) {
                tagScore += 22.0 * it->second;
            }
        }
    }
    score += std::min(42.0, tagScore) + subScore;

    if (candFam.empty()) {
        candFam = classifyGenreFamily(t.genre.empty() ? t.tagList : t.genre);
    }
    if (!centroid.familyWeights.empty() && !candFam.empty()) {
        auto it = centroid.familyWeights.find(candFam);
        if (it != centroid.familyWeights.end() && it->second > 0.05) {
            score += 18.0 * std::min(1.0, it->second);
        } else if (subScore <= 0.1 && tagScore < 8.0) {
            // Incompatible genre with no subgenre/tag evidence (even if co-occurrence is noisy)
            score -= (coOccurrenceCount >= 2) ? 38.0 : 42.0;
        }
    }

    // Prevent seed-artist flooding: mix/wave recommendations prioritize diverse peer artists
    const auto candArtistKeys = extractEffectiveArtistKeys(t);
    bool isSeedArtist = false;
    for (const auto& ak : candArtistKeys) {
        if (centroid.seedArtistKeys.contains(ak)) {
            isSeedArtist = true;
            break;
        }
    }
    if (isSeedArtist) {
        score += seedArtistAdjust;
    }

    // Vocal language / script cohesion
    const bool isForeignNonEuro = containsForeignNonEuroScript(t.title) || containsForeignNonEuroScript(t.artistName);
    if (isForeignNonEuro && centroid.nonEuroAffinity < 0.12) {
        return -900.0;
    }
    const bool isCyr = containsCyrillicScript(t.title) || containsCyrillicScript(t.artistName) || containsCyrillicScript(t.tagList);
    if (centroid.cyrillicAffinity >= 0.45) {
        score += isCyr ? 22.0 : -14.0;
    } else if (centroid.cyrillicAffinity <= 0.08 && isCyr && coOccurrenceCount < 2) {
        score -= 10.0;
    }

    // Runtime similarity & podcast guard
    if (t.durationMs > 0 && centroid.hasDuration) {
        const double diffMs = std::abs(static_cast<double>(t.durationMs) - centroid.avgDurationMs);
        if (diffMs <= 45000.0) score += 8.0;
        else if (diffMs > 180000.0) score -= 18.0;
        if (!centroid.wantsExtended && centroid.avgDurationMs < 330000.0 && t.durationMs > 420000) {
            score -= 36.0;  // Keep long mixes/podcasts out of normal-length song recommendations
        } else if (centroid.avgDurationMs >= 110000.0 && t.durationMs < 65000) {
            score -= 22.0;  // Downrank <65s snippets against full tracks
        }
    }
    if (t.tagList.empty() && t.genre.empty() && coOccurrenceCount < 2) {
        score -= 16.0;
    }

    // Engagement quality & micro-upload outlier filter
    const double playsLog = (t.playbackCount > 0) ? std::log10(static_cast<double>(t.playbackCount) + 10.0) : 1.0;
    if (t.playbackCount > 0 && t.playbackCount < 300) {
        if (coOccurrenceCount < 2 && tagScore < 6.0 && subScore <= 0.1) {
            return -900.0;
        }
        score -= 22.0;
    } else if (t.playbackCount > 0 && t.playbackCount < 1000) {
        score -= 10.0;
    } else if (t.playbackCount >= 5000) {
        score += std::min(10.0, playsLog * 1.4);
    }
    if (t.playbackCount >= 1000 && t.likesCount > 0) {
        const double ratio = static_cast<double>(t.likesCount) / static_cast<double>(t.playbackCount);
        if (ratio >= 0.025) score += 6.0;
    }

    return score;
}

std::string normalizeArtistKey(const core::Track& t) {
    const auto keys = extractEffectiveArtistKeys(t);
    for (const auto& k : keys) {
        if (k.rfind("id:", 0) != 0) {
            return k;
        }
    }
    return keys.empty() ? std::string{} : keys.front();
}

int64_t nowEpochSec() {
    return std::chrono::duration_cast<std::chrono::seconds>(
               std::chrono::system_clock::now().time_since_epoch())
        .count();
}

}  // namespace

std::vector<core::Track> SoundCloudClient::rankSimilarCandidates(
    const std::vector<std::pair<core::Track, double>>& weightedSeeds,
    std::vector<ScoredCandidateInput> candidates,
    const std::unordered_set<int64_t>& excludeIds,
    const std::unordered_set<std::string>& excludeSongKeys,
    size_t targetCount,
    size_t maxPerArtist,
    double jitterAmplitude,
    size_t artistCooldown,
    double seedArtistAdjust,
    size_t maxSeedArtistTracks) {
    std::vector<core::Track> out;
    if (candidates.empty() || targetCount == 0) return out;

    const TasteCentroid centroid = buildCentroidFromTracks(weightedSeeds);
    std::mt19937 rng(std::random_device{}());
    std::uniform_real_distribution<double> jitterDist(-jitterAmplitude, jitterAmplitude);

    struct RankedEntry {
        core::Track track;
        double baseScore = 0.0;
        std::vector<std::string> artistKeys;
        bool sharesSeedArtist = false;
        std::string songKey;
    };

    std::vector<RankedEntry> pool;
    pool.reserve(candidates.size());
    std::unordered_set<int64_t> seenCandIds;
    for (auto& cand : candidates) {
        if (cand.track.id <= 0 || !cand.track.isPlayable()) continue;
        if (excludeIds.contains(cand.track.id) || centroid.seedIds.contains(cand.track.id)) continue;
        if (!seenCandIds.insert(cand.track.id).second) continue;

        const std::string sk = normalizedSongDedupKey(cand.track);
        if (sk.size() >= 4 && excludeSongKeys.contains(sk)) continue;

        double sc = scoreCandidateAgainstCentroid(
            cand.track, centroid, cand.coOccurrence, cand.sourceBonus, seedArtistAdjust);
        if (sc <= -500.0) continue;
        if (jitterAmplitude > 0.01) {
            sc += jitterDist(rng);
        }
        auto aKeys = extractEffectiveArtistKeys(cand.track);
        bool sharesSeed = false;
        for (const auto& ak : aKeys) {
            if (centroid.seedArtistKeys.contains(ak)) {
                sharesSeed = true;
                break;
            }
        }
        pool.push_back(RankedEntry{std::move(cand.track), sc, std::move(aKeys), sharesSeed, sk});
    }

    if (pool.empty()) return out;

    std::sort(pool.begin(), pool.end(), [](const RankedEntry& a, const RankedEntry& b) {
        return a.baseScore > b.baseScore;
    });

    std::vector<bool> used(pool.size(), false);
    std::unordered_map<std::string, size_t> artistCounts;
    std::unordered_set<std::string> usedSongKeys = excludeSongKeys;
    std::deque<std::vector<std::string>> recentArtists;
    const size_t artistCap = std::max<size_t>(1, maxPerArtist);
    const size_t effectiveCooldown = std::max<size_t>(1, artistCooldown);
    size_t seedArtistPicked = 0;

    auto maxCountFor = [&](const std::vector<std::string>& keys) -> size_t {
        size_t m = 0;
        for (const auto& k : keys) {
            auto it = artistCounts.find(k);
            if (it != artistCounts.end()) m = std::max(m, it->second);
        }
        return m;
    };

    auto hitsCooldown = [&](const std::vector<std::string>& keys, size_t window) -> bool {
        if (window == 0 || recentArtists.empty()) return false;
        const size_t check = std::min(window, recentArtists.size());
        const size_t start = recentArtists.size() - check;
        for (size_t idx = start; idx < recentArtists.size(); ++idx) {
            for (const auto& k : keys) {
                for (const auto& rk : recentArtists[idx]) {
                    if (k == rk) return true;
                }
            }
        }
        return false;
    };

    out.reserve(std::min(targetCount, pool.size()));
    for (size_t pass = 0; pass < 3 && out.size() < targetCount; ++pass) {
        const size_t passCap = (pass == 0) ? artistCap : (artistCap + 1);
        const size_t passCooldown = (pass == 0) ? effectiveCooldown : ((pass == 1) ? std::min<size_t>(2, effectiveCooldown) : 1);
        while (out.size() < targetCount) {
            size_t bestIdx = pool.size();
            double bestAdj = -1e9;
            for (size_t i = 0; i < pool.size(); ++i) {
                if (used[i]) continue;
                const auto& e = pool[i];
                if (e.songKey.size() >= 4 && usedSongKeys.contains(e.songKey)) continue;

                const size_t aCnt = maxCountFor(e.artistKeys);
                if (pass < 2 && aCnt >= passCap) continue;
                if (e.sharesSeedArtist) {
                    if (seedArtistPicked >= maxSeedArtistTracks && pass < 2) continue;
                    if (pass == 0 && out.size() < 4 && maxSeedArtistTracks > 0 && pool.size() > 6) continue;
                }
                if (hitsCooldown(e.artistKeys, passCooldown)) continue;

                // Strong repeat fatigue so every unique matching artist leads before repeats appear
                const double adj = e.baseScore - static_cast<double>(aCnt) * 32.0 - (e.sharesSeedArtist ? 10.0 : 0.0);
                if (adj > bestAdj) {
                    bestAdj = adj;
                    bestIdx = i;
                }
            }
            if (bestIdx >= pool.size()) break;
            used[bestIdx] = true;
            const auto& chosen = pool[bestIdx];
            if (chosen.songKey.size() >= 4) usedSongKeys.insert(chosen.songKey);
            for (const auto& ak : chosen.artistKeys) {
                artistCounts[ak] += 1;
            }
            if (chosen.sharesSeedArtist) ++seedArtistPicked;
            recentArtists.push_back(chosen.artistKeys);
            if (recentArtists.size() > effectiveCooldown) {
                recentArtists.pop_front();
            }
            out.push_back(chosen.track);
        }
    }
    return out;
}

void SoundCloudClient::interleaveDiverseTracks(
    const std::vector<std::vector<core::Track>>& buckets,
    std::unordered_set<int64_t>& pickedIds,
    size_t targetTotal,
    std::vector<core::Track>& outTracks,
    size_t maxPerArtist) {
    const size_t artistCap = std::max<size_t>(1, maxPerArtist);
    size_t maxLen = 0;
    for (const auto& b : buckets) {
        maxLen = std::max(maxLen, b.size());
    }

    std::unordered_map<std::string, size_t> artistCounts;
    std::unordered_set<std::string> seenSongKeys;
    std::vector<std::string> lastArtistKeys;
    for (const auto& existing : outTracks) {
        lastArtistKeys = extractEffectiveArtistKeys(existing);
        for (const auto& ak : lastArtistKeys) {
            artistCounts[ak] += 1;
        }
        const std::string sk = normalizedSongDedupKey(existing);
        if (sk.size() >= 4) {
            seenSongKeys.insert(sk);
        }
    }

    std::vector<core::Track> deferred;

    auto canAddUnique = [&](const core::Track& t) -> bool {
        if (t.id <= 0 || !t.isPlayable() || pickedIds.contains(t.id)) return false;
        const std::string sk = normalizedSongDedupKey(t);
        if (sk.size() >= 4 && seenSongKeys.contains(sk)) return false;
        return true;
    };

    auto maxAndSame = [&](const std::vector<std::string>& keys, bool& outSameAsPrev) -> size_t {
        size_t m = 0;
        outSameAsPrev = false;
        for (const auto& k : keys) {
            auto it = artistCounts.find(k);
            if (it != artistCounts.end()) m = std::max(m, it->second);
            for (const auto& lk : lastArtistKeys) {
                if (k == lk) outSameAsPrev = true;
            }
        }
        return m;
    };

    auto pushTrack = [&](const core::Track& t, std::vector<std::string> keys) {
        pickedIds.insert(t.id);
        const std::string sk = normalizedSongDedupKey(t);
        if (sk.size() >= 4) {
            seenSongKeys.insert(sk);
        }
        for (const auto& ak : keys) {
            artistCounts[ak] += 1;
        }
        lastArtistKeys = std::move(keys);
        outTracks.push_back(t);
    };

    for (size_t row = 0; row < maxLen && outTracks.size() < targetTotal; ++row) {
        for (const auto& b : buckets) {
            if (row >= b.size() || outTracks.size() >= targetTotal) {
                continue;
            }
            const auto& t = b[row];
            if (!canAddUnique(t)) continue;
            auto keys = extractEffectiveArtistKeys(t);
            bool sameAsPrev = false;
            const size_t curCount = maxAndSame(keys, sameAsPrev);
            if (sameAsPrev || curCount >= artistCap) {
                deferred.push_back(t);
                continue;
            }
            pushTrack(t, std::move(keys));
        }
    }

    // Pass 1 on deferred: strictly obey per-artist diversity cap & non-consecutive rule
    for (const auto& t : deferred) {
        if (outTracks.size() >= targetTotal) break;
        if (!canAddUnique(t)) continue;
        auto keys = extractEffectiveArtistKeys(t);
        bool sameAsPrev = false;
        const size_t curCount = maxAndSame(keys, sameAsPrev);
        if (!sameAsPrev && curCount < artistCap) {
            pushTrack(t, std::move(keys));
        }
    }

    // Pass 2 on deferred: fill toward healthy minimum (45 for large 40-80 mixes, 10 for small batches)
    const size_t minGraceTotal = (targetTotal >= 30) ? std::min<size_t>(targetTotal, 45) : std::min<size_t>(targetTotal, 10);
    for (size_t capBoost = 1; capBoost <= 2 && outTracks.size() < minGraceTotal; ++capBoost) {
        const size_t relaxedCap = artistCap + capBoost;
        for (const auto& t : deferred) {
            if (outTracks.size() >= targetTotal) break;
            if (!canAddUnique(t)) continue;
            auto keys = extractEffectiveArtistKeys(t);
            bool sameAsPrev = false;
            const size_t curCount = maxAndSame(keys, sameAsPrev);
            if (!sameAsPrev && curCount < relaxedCap) {
                pushTrack(t, std::move(keys));
            }
        }
    }
}

SoundCloudClient::SoundCloudClient(core::DiskCache& cache, SessionStore& sessionStore, RuBypassProxy* bypassProxy)
    : cache_(cache), sessionStore_(sessionStore) {
    if (bypassProxy) {
        http_.attachBypassProxy(bypassProxy);
    }
    const SessionData saved = sessionStore_.loadSession();
    oauthToken_ = saved.oauthToken;
    clientId_ = saved.clientId;
    refreshToken_ = saved.refreshToken;
    tokenExpiresAtSec_ = parseJwtClaims(oauthToken_).exp;
    refreshOfflineIds();
}

void SoundCloudClient::persistSession() {
    SessionData data;
    {
        std::scoped_lock lock(authMutex_);
        data.oauthToken = oauthToken_;
        data.clientId = clientId_;
        data.refreshToken = refreshToken_;
    }
    sessionStore_.saveSession(data);
}

void SoundCloudClient::setSession(std::string oauthToken, std::string clientId, std::string refreshToken) {
    const JwtClaims claims = parseJwtClaims(oauthToken);
    {
        std::scoped_lock lock(authMutex_);
        const bool sameToken = (oauthToken == oauthToken_);
        oauthToken_ = std::move(oauthToken);
        if (!clientId.empty()) {
            clientId_ = std::move(clientId);
        } else if (!claims.clientId.empty()) {
            clientId_ = claims.clientId;
        }
        if (!refreshToken.empty()) {
            refreshToken_ = std::move(refreshToken);
        } else if (!sameToken) {
            refreshToken_.clear();
        }
        deadRefreshToken_.clear();
        tokenExpiresAtSec_ = claims.exp;
    }
    persistSession();
}

void SoundCloudClient::setAuthRefreshedCallback(
    std::function<void(const std::string&, const std::string&)> cb) {
    std::scoped_lock lock(authCbMutex_);
    authRefreshedCb_ = std::move(cb);
}

void SoundCloudClient::clearSession() {
    {
        std::scoped_lock lock(authMutex_);
        oauthToken_.clear();
        refreshToken_.clear();
        deadRefreshToken_.clear();
        tokenExpiresAtSec_ = 0;
    }
    meUserId_.store(0);
    likedIdsLoaded_.store(false);
    followedIdsLoaded_.store(false);
    repostedIdsLoaded_.store(false);
    {
        std::scoped_lock lock(likesMutex_);
        likedTrackIds_.clear();
        followedArtistIds_.clear();
        repostedTrackIds_.clear();
    }
    {
        std::scoped_lock lock(trackCacheMutex_);
        for (auto& [id, t] : trackCache_) {
            t.liked = false;
            t.reposted = false;
        }
    }
    sessionStore_.clearSession();
}

bool SoundCloudClient::hasAuthToken() const {
    std::scoped_lock lock(authMutex_);
    return !oauthToken_.empty();
}

std::string SoundCloudClient::oauthToken() const {
    std::scoped_lock lock(authMutex_);
    return oauthToken_;
}

std::string SoundCloudClient::clientId() const {
    std::scoped_lock lock(authMutex_);
    return clientId_;
}

std::string SoundCloudClient::refreshToken() const {
    std::scoped_lock lock(authMutex_);
    return refreshToken_;
}

bool SoundCloudClient::hasRefreshToken() const {
    std::scoped_lock lock(authMutex_);
    return !refreshToken_.empty();
}

bool SoundCloudClient::isRefreshDead() {
    std::scoped_lock lock(authMutex_);
    return refreshToken_.empty() || (!deadRefreshToken_.empty() && deadRefreshToken_ == refreshToken_);
}

bool SoundCloudClient::adoptRefreshToken(const std::string& oauthToken, const std::string& refreshToken) {
    if (oauthToken.empty() || refreshToken.empty()) {
        return false;
    }
    {
        std::scoped_lock lock(authMutex_);
        if (oauthToken_.empty() || !refreshToken_.empty()) {
            return false;
        }
        if (oauthToken != oauthToken_) {
            return false;
        }
        refreshToken_ = refreshToken;
        deadRefreshToken_.clear();
    }
    persistSession();
    const auto accounts = sessionStore_.loadAccounts();
    for (auto acc : accounts) {
        if (acc.oauthToken == oauthToken && acc.refreshToken != refreshToken) {
            acc.refreshToken = refreshToken;
            (void)sessionStore_.upsertAccount(acc);
        }
    }
    return true;
}

RefreshResult SoundCloudClient::refreshSession(std::string_view failedToken) {
    std::scoped_lock refreshLock(refreshMutex_);
    std::string oldToken;
    std::string refreshTok;
    std::string cid;
    {
        std::scoped_lock lock(authMutex_);
        oldToken = oauthToken_;
        if (!oldToken.empty() && !failedToken.empty() && oldToken != failedToken) {
            // Another thread already refreshed the session.
            return RefreshResult::Success;
        }
        if (oldToken.empty()) {
            return RefreshResult::NoRefreshToken;
        }
        if (refreshToken_.empty()) {
            return RefreshResult::NoRefreshToken;
        }
        if (!deadRefreshToken_.empty() && deadRefreshToken_ == refreshToken_) {
            return RefreshResult::InvalidGrant;
        }
        refreshTok = refreshToken_;
        cid = clientId_;
    }

    // Refresh tokens are bound to the client that issued them; the JWT claim is
    // the most reliable source, the scraped web client_id is the fallback.
    const JwtClaims claims = parseJwtClaims(oldToken);
    if (!claims.clientId.empty()) {
        cid = claims.clientId;
    }
    if (cid.empty()) {
        if (ensureClientId(false)) {
            cid = clientId();
        }
    }
    if (cid.empty()) {
        return RefreshResult::TransientError;
    }

    const std::map<std::string, std::string> headers{
        {"Accept", "application/json"},
        {"Content-Type", "application/x-www-form-urlencoded"},
        {"Origin", "https://soundcloud.com"},
        {"Referer", "https://soundcloud.com/"},
    };
    const std::string body =
        "grant_type=refresh_token&refresh_token=" + HttpClient::urlEncode(refreshTok) +
        "&client_id=" + HttpClient::urlEncode(cid);
    const HttpResponse resp = http_.request(
        "POST", "https://secure.soundcloud.com/oauth/token", headers, body);

    if (resp.statusCode == 0) {
        return RefreshResult::TransientError;
    }
    if (!resp.ok()) {
        if (resp.statusCode == 400 || resp.statusCode == 401) {
            std::string errCode;
            try {
                const auto j = nlohmann::json::parse(resp.body);
                if (j.is_object() && j.contains("error") && j["error"].is_string()) {
                    errCode = j["error"].get<std::string>();
                }
            } catch (...) {
            }
            if (errCode == "invalid_grant") {
                std::scoped_lock lock(authMutex_);
                if (oauthToken_ == oldToken && refreshToken_ == refreshTok) {
                    deadRefreshToken_ = refreshTok;
                }
                return RefreshResult::InvalidGrant;
            }
        }
        return RefreshResult::TransientError;
    }

    std::string newToken;
    std::string newRefresh;
    int64_t expiresIn = 0;
    try {
        const auto j = nlohmann::json::parse(resp.body);
        if (j.is_object()) {
            if (j.contains("access_token") && j["access_token"].is_string()) {
                newToken = j["access_token"].get<std::string>();
            }
            if (j.contains("refresh_token") && j["refresh_token"].is_string()) {
                newRefresh = j["refresh_token"].get<std::string>();
            }
            if (j.contains("expires_in") && j["expires_in"].is_number()) {
                expiresIn = static_cast<int64_t>(j["expires_in"].get<double>());
            }
        }
    } catch (...) {
        return RefreshResult::TransientError;
    }
    if (newToken.empty()) {
        return RefreshResult::TransientError;
    }
    if (newRefresh.empty()) {
        newRefresh = refreshTok;
    }

    int64_t newExp = parseJwtClaims(newToken).exp;
    if (newExp <= 0 && expiresIn > 0) {
        newExp = nowEpochSec() + expiresIn;
    }

    {
        std::scoped_lock lock(authMutex_);
        if (oauthToken_ != oldToken) {
            // Session changed (account switch / sign out) while refresh was in flight.
            return RefreshResult::Success;
        }
        oauthToken_ = newToken;
        refreshToken_ = newRefresh;
        deadRefreshToken_.clear();
        tokenExpiresAtSec_ = newExp;
    }
    persistSession();

    // Keep saved accounts in sync with the rotated tokens.
    {
        const auto accounts = sessionStore_.loadAccounts();
        for (auto acc : accounts) {
            if (acc.oauthToken == oldToken || acc.refreshToken == refreshTok) {
                acc.oauthToken = newToken;
                acc.refreshToken = newRefresh;
                (void)sessionStore_.upsertAccount(acc);
            }
        }
    }

    std::function<void(const std::string&, const std::string&)> cb;
    {
        std::scoped_lock lock(authCbMutex_);
        cb = authRefreshedCb_;
    }
    if (cb) {
        cb(newToken, newRefresh);
    }
    return RefreshResult::Success;
}

bool SoundCloudClient::ensureFreshToken() {
    std::string token;
    int64_t expiresAt = 0;
    bool canRefresh = false;
    {
        std::scoped_lock lock(authMutex_);
        token = oauthToken_;
        expiresAt = tokenExpiresAtSec_;
        canRefresh = !refreshToken_.empty() && deadRefreshToken_ != refreshToken_;
    }
    if (token.empty()) {
        return true;
    }
    if (expiresAt <= 0) {
        const JwtClaims claims = parseJwtClaims(token);
        if (claims.exp <= 0) {
            return true;
        }
        expiresAt = claims.exp;
        std::scoped_lock lock(authMutex_);
        if (oauthToken_ == token) {
            tokenExpiresAtSec_ = claims.exp;
        }
    }
    if (nowEpochSec() + 120 < expiresAt) {
        return true;
    }
    if (!canRefresh) {
        return false;
    }
    return refreshSession(token) == RefreshResult::Success;
}

bool SoundCloudClient::ensureClientId(bool forceRefresh) {
    if (!forceRefresh) {
        std::scoped_lock lock(authMutex_);
        if (!clientId_.empty()) {
            return true;
        }
    }

    const auto page = http_.get("https://soundcloud.com/discover");
    if (!page.ok()) {
        return false;
    }
    if (const std::string ver = extractAppVersion(page.body); !ver.empty()) {
        std::scoped_lock lock(authMutex_);
        appVersion_ = ver;
    }
    auto scripts = extractAssetScriptUrls(page.body);
    if (scripts.empty()) {
        return false;
    }

    // SoundCloud places client_id near the tail asset bundles.
    const size_t start = scripts.size() > 8 ? scripts.size() - 8 : 0;
    for (size_t i = scripts.size(); i > start; --i) {
        const auto jsResp = http_.get(scripts[i - 1]);
        if (!jsResp.ok()) {
            continue;
        }
        const std::string found = extractClientIdFromJs(jsResp.body);
        if (!found.empty()) {
            {
                std::scoped_lock lock(authMutex_);
                clientId_ = found;
            }
            persistSession();
            return true;
        }
    }
    return false;
}

std::map<std::string, std::string> SoundCloudClient::buildApiHeaders(bool includeAuth) const {
    std::map<std::string, std::string> headers{
        {"Accept", "application/json"},
        {"Cache-Control", "no-cache"},
        {"Pragma", "no-cache"},
        {"Origin", "https://soundcloud.com"},
        {"Referer", "https://soundcloud.com/"},
    };
    if (includeAuth) {
        const std::string token = oauthToken();
        if (!token.empty()) {
            headers["Authorization"] = "OAuth " + token;
        }
    }
    return headers;
}

std::string SoundCloudClient::appendClientId(std::string_view url) const {
    const std::string cid = clientId();
    std::string out(url);
    if (out.rfind("http", 0) != 0) {
        if (!out.empty() && out.front() != '/') {
            out = "/" + out;
        }
        out = std::string(kApiBase) + out;
    }
    if (!cid.empty() && out.find("client_id=") == std::string::npos) {
        out += (out.find('?') == std::string::npos) ? "?client_id=" : "&client_id=";
        out += HttpClient::urlEncode(cid);
    }
    return out;
}

HttpResponse SoundCloudClient::apiGet(
    std::string_view pathOrUrl,
    bool allowClientIdRetry,
    const std::atomic<bool>* cancelFlag) {
    if (!ensureClientId(false)) {
        HttpResponse err;
        err.error = "Unable to resolve SoundCloud client_id";
        return err;
    }
    (void)ensureFreshToken();

    const std::string fullUrl = appendClientId(pathOrUrl);
    const std::string tokenUsed = oauthToken();
    HttpResponse resp = http_.get(fullUrl, buildApiHeaders(true), cancelFlag);
    if (resp.statusCode == 401 || resp.statusCode == 403) {
        // An expired or revoked access token: refresh it once with the
        // refresh token, then replay the request with the new token.
        if (!tokenUsed.empty() && hasRefreshToken()) {
            if (refreshSession(tokenUsed) == RefreshResult::Success) {
                const std::string retriedUrl = appendClientId(pathOrUrl);
                resp = http_.get(retriedUrl, buildApiHeaders(true), cancelFlag);
            }
        }
        // A cached public client_id can also go stale; refresh it once when allowed.
        if ((resp.statusCode == 401 || resp.statusCode == 403) && allowClientIdRetry) {
            if (ensureClientId(true)) {
                const std::string retriedUrl = appendClientId(pathOrUrl);
                resp = http_.get(retriedUrl, buildApiHeaders(true), cancelFlag);
            }
        }
    }
    return resp;
}

std::optional<core::User> SoundCloudClient::fetchMe(std::string* outError) {
    if (!hasAuthToken()) {
        return std::nullopt;
    }
    auto resp = apiGet("/me", false);
    if (resp.statusCode == 401 || resp.statusCode == 403) {
        // A cached public client_id can go stale before the OAuth token does.
        // Refresh client_id once and retry before declaring the session expired.
        if (!ensureClientId(true)) {
            if (outError) {
                *outError = resp.error.empty()
                                ? ("HTTP " + std::to_string(resp.statusCode))
                                : resp.error;
            }
            return std::nullopt;
        }
        resp = apiGet("/me", false);
    }
    if (resp.statusCode == 401 || resp.statusCode == 403) {
        if (outError) {
            if (isRefreshDead()) {
                *outError = "Session expired";
            } else {
                // The refresh token is still present but refreshing failed
                // transiently (network / endpoint hiccup): keep the session.
                *outError = "Session refresh failed";
            }
        }
        return std::nullopt;
    }
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return std::nullopt;
    }
    try {
        const auto j = nlohmann::json::parse(resp.body);
        core::User u = core::parseUserJson(j);
        if (u.id > 0) {
            meUserId_.store(u.id);
            return u;
        }
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
    }
    return std::nullopt;
}

DiscoverData SoundCloudClient::fetchDiscover(bool forceRefresh) {
    DiscoverData result;
    const std::string cacheKey = std::string("discover:") + (hasAuthToken() ? "auth" : "anon");
    if (!forceRefresh) {
        if (const auto cached = cache_.getText(cacheKey, std::chrono::seconds(300))) {
            try {
                const auto j = nlohmann::json::parse(*cached);
                if (j.is_object() && j.contains("mixed")) {
                    result.mixSections = core::parseMixedSelectionsJson(j["mixed"]);
                    for (const auto& sec : result.mixSections) {
                        cachePlaylists(sec.items);
                    }
                }
                if (j.contains("charts")) {
                    auto fc = core::parseChartsJson(j["charts"]);
                    result.chartTracks = std::move(fc.tracks);
                    applyLikedFlags(result.chartTracks);
                }
                if (!result.mixSections.empty() || !result.chartTracks.empty()) {
                    result.fromCache = true;
                    return result;
                }
            } catch (...) {
            }
        }
    }

    const auto mixResp = apiGet("/mixed-selections?limit=20&offset=0");
    const auto chartsResp = apiGet("/charts?kind=trending&genre=soundcloud%3Agenres%3Aall-music&limit=25&offset=0");

    nlohmann::json cacheBundle;
    if (mixResp.ok()) {
        try {
            const auto j = nlohmann::json::parse(mixResp.body);
            result.mixSections = core::parseMixedSelectionsJson(j);
            for (const auto& sec : result.mixSections) {
                cachePlaylists(sec.items);
            }
            cacheBundle["mixed"] = j;
        } catch (const std::exception& e) {
            result.error = e.what();
        }
    } else {
        result.error = mixResp.error.empty() ? ("HTTP " + std::to_string(mixResp.statusCode)) : mixResp.error;
    }

    if (chartsResp.ok()) {
        try {
            const auto j = nlohmann::json::parse(chartsResp.body);
            auto fc = core::parseChartsJson(j);
            result.chartTracks = std::move(fc.tracks);
            applyLikedFlags(result.chartTracks);
            cacheBundle["charts"] = j;
        } catch (...) {
        }
    }

    if (!cacheBundle.empty()) {
        cache_.putText(cacheKey, core::safeJsonDump(cacheBundle));
    }
    cacheTracks(result.chartTracks);
    return result;
}

core::FeedCollection SoundCloudClient::fetchStream(
    std::string_view nextHref,
    std::string* outError,
    bool forceRefresh) {
    if (!hasAuthToken()) {
        if (outError) *outError = "Auth required";
        return {};
    }
    const std::string endpoint = nextHref.empty() ? "/stream?limit=40" : std::string(nextHref);
    auto resp = apiGet(endpoint);
    if (!resp.ok() && nextHref.empty()) {
        const int64_t uid = meUserId_.load();
        if (uid > 0) {
            resp = apiGet("/stream/users/" + std::to_string(uid) + "?limit=40");
        }
    }
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        auto fc = core::parseStreamJson(nlohmann::json::parse(resp.body));
        std::unordered_set<int64_t> seenTrackIds;
        for (const auto& t : fc.tracks) {
            seenTrackIds.insert(t.id);
        }

        // Pull second stream page when full refresh has more items or stream first page was sparse
        if (nextHref.empty() && !fc.nextHref.empty() && (forceRefresh || fc.tracks.size() < 25)) {
            const auto page2 = apiGet(fc.nextHref);
            if (page2.ok()) {
                try {
                    auto fc2 = core::parseStreamJson(nlohmann::json::parse(page2.body));
                    fc.nextHref = std::move(fc2.nextHref);
                    for (auto& t : fc2.tracks) {
                        if (t.id > 0 && seenTrackIds.insert(t.id).second) {
                            fc.tracks.push_back(std::move(t));
                        }
                    }
                    std::unordered_set<std::string> seenPl;
                    for (const auto& p : fc.playlists) {
                        seenPl.insert(!p.urn.empty() ? p.urn : std::to_string(p.id));
                    }
                    for (auto& p : fc2.playlists) {
                        const std::string k = !p.urn.empty() ? p.urn : std::to_string(p.id);
                        if (seenPl.insert(k).second) {
                            fc.playlists.push_back(std::move(p));
                        }
                    }
                } catch (...) {
                }
            }
        }

        // Enrich full feed refresh with fresh tracks from followed artists and personalized taste
        if (nextHref.empty() && (forceRefresh || fc.tracks.size() < 25)) {
            std::mt19937 rng(std::random_device{}());
            if (!followedIdsLoaded_.load()) {
                refreshFollowedArtistIds();
            }
            auto followedIds = followedArtistIdsSnapshot();
            std::shuffle(followedIds.begin(), followedIds.end(), rng);
            const size_t artistSample = std::min<size_t>(followedIds.size(), forceRefresh ? 4 : 3);
            for (size_t i = 0; i < artistSample && fc.tracks.size() < 60; ++i) {
                const auto trResp = apiGet("/users/" + std::to_string(followedIds[i]) + "/tracks?limit=8");
                if (!trResp.ok()) continue;
                try {
                    auto aFc = core::parseCollectionJson(nlohmann::json::parse(trResp.body), "track");
                    std::shuffle(aFc.tracks.begin(), aFc.tracks.end(), rng);
                    for (auto& t : aFc.tracks) {
                        if (t.id > 0 && t.isPlayable() && seenTrackIds.insert(t.id).second) {
                            fc.tracks.push_back(std::move(t));
                        }
                    }
                } catch (...) {
                }
            }

            // If user follows very few artists, enrich feed personally from likes/history related picks
            if (fc.tracks.size() < 16) {
                std::vector<int64_t> personalSeeds;
                auto likes = likedTrackIdsSnapshot();
                if (!likes.empty()) {
                    std::shuffle(likes.begin(), likes.end(), rng);
                    for (size_t i = 0; i < likes.size() && personalSeeds.size() < 2; ++i) {
                        personalSeeds.push_back(likes[i]);
                    }
                }
                for (const auto& ht : sessionStore_.loadLocalHistory()) {
                    if (personalSeeds.size() >= 3) break;
                    if (ht.id > 0) personalSeeds.push_back(ht.id);
                }
                for (int64_t sid : personalSeeds) {
                    if (fc.tracks.size() >= 30) break;
                    auto rel = fetchRelatedTracks(sid);
                    std::shuffle(rel.begin(), rel.end(), rng);
                    for (auto& t : rel) {
                        if (t.id > 0 && t.isPlayable() && seenTrackIds.insert(t.id).second) {
                            fc.tracks.push_back(std::move(t));
                            if (fc.tracks.size() >= 30) break;
                        }
                    }
                }
            }
        }

        applyLikedFlags(fc.tracks);
        cacheTracks(fc.tracks);
        for (auto& pl : fc.playlists) {
            applyLikedFlags(pl);
            cachePlaylist(pl);
        }
        return fc;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

core::FeedCollection SoundCloudClient::fetchLikes(std::string_view nextHref, std::string* outError) {
    if (!hasAuthToken()) {
        if (outError) *outError = "Auth required";
        return {};
    }
    int64_t uid = meUserId_.load();
    if (uid <= 0) {
        if (const auto me = fetchMe(outError)) {
            uid = me->id;
        }
    }
    if (uid <= 0) {
        if (outError && outError->empty()) *outError = "Unable to resolve current user";
        return {};
    }
    const std::string endpoint = nextHref.empty()
                                     ? ("/users/" + std::to_string(uid) + "/track_likes?limit=50")
                                     : std::string(nextHref);
    const auto resp = apiGet(endpoint);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        auto fc = core::parseCollectionJson(nlohmann::json::parse(resp.body), "track");
        if (nextHref.empty()) {
            refreshLikedIds();
        }
        {
            std::scoped_lock lock(likesMutex_);
            for (auto& t : fc.tracks) {
                t.liked = true;
                likedTrackIds_.insert(t.id);
                t.reposted = repostedTrackIds_.contains(t.id);
                t.offlineCached = offlineTrackIds_.contains(t.id);
            }
            likedIdsLoaded_.store(true);
        }
        cacheTracks(fc.tracks);
        return fc;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

std::vector<core::Playlist> SoundCloudClient::fetchLibraryPlaylists(std::string* outError) {
    if (!hasAuthToken()) {
        if (outError) *outError = "Auth required";
        return {};
    }
    auto resp = apiGet("/me/library/all?limit=50");
    if (!resp.ok()) {
        resp = apiGet("/me/playlists?limit=50");
    }
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        auto fc = core::parseCollectionJson(nlohmann::json::parse(resp.body), "playlist");
        for (auto& pl : fc.playlists) {
            applyLikedFlags(pl);
            cachePlaylist(pl);
        }
        return fc.playlists;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

std::vector<core::Track> SoundCloudClient::fetchPlayHistory(std::string* outError) {
    std::vector<core::Track> merged;
    std::unordered_set<int64_t> seenIds;

    for (auto& t : sessionStore_.loadLocalHistory()) {
        if (t.id > 0 && !t.title.empty() && seenIds.insert(t.id).second) {
            merged.push_back(std::move(t));
        }
    }

    if (hasAuthToken()) {
        const auto resp = apiGet("/me/play-history/tracks?limit=40");
        if (resp.ok()) {
            try {
                auto fc = core::parseCollectionJson(nlohmann::json::parse(resp.body), "track");
                for (auto& t : fc.tracks) {
                    if (t.id > 0 && !t.title.empty() && seenIds.insert(t.id).second) {
                        merged.push_back(std::move(t));
                    }
                }
            } catch (const std::exception& e) {
                if (outError) *outError = e.what();
            }
        }
    }
    applyLikedFlags(merged);
    return merged;
}

std::vector<core::Playlist> SoundCloudClient::fetchRecentMixes(std::string* outError) {
    auto isStation = [](const core::Playlist& pl) {
        if (pl.trackingFeatureName == "personalized-tracks") return true;
        return pl.title.rfind("Related tracks:", 0) == 0;
    };
    auto makeKey = [](const core::Playlist& pl) -> std::string {
        if (!pl.urn.empty()) return pl.urn;
        if (pl.id > 0) return std::to_string(pl.id);
        return pl.title;
    };

    std::vector<core::Playlist> merged;
    std::unordered_set<std::string> seen;

    for (auto& pl : sessionStore_.loadLocalMixes()) {
        if (pl.title.empty() || isStation(pl)) continue;
        const std::string key = makeKey(pl);
        if (!key.empty() && seen.insert(key).second) {
            cachePlaylist(pl);
            merged.push_back(std::move(pl));
        }
    }

    if (hasAuthToken()) {
        const auto resp = apiGet("/me/play-history/contexts?limit=25");
        if (resp.ok()) {
            try {
                const auto j = nlohmann::json::parse(resp.body);
                if (j.is_object() && j.contains("collection") && j["collection"].is_array()) {
                    for (const auto& entry : j["collection"]) {
                        if (!entry.is_object()) continue;
                        const std::string kind = entry.value("kind", "");
                        if (kind == "station" || kind == "user") continue;

                        core::Playlist pl;
                        if (entry.contains("system_playlist") && entry["system_playlist"].is_object()) {
                            pl = core::parsePlaylistJson(entry["system_playlist"]);
                            pl.isMix = true;
                        } else if (entry.contains("playlist") && entry["playlist"].is_object()) {
                            pl = core::parsePlaylistJson(entry["playlist"]);
                        }
                        if (pl.title.empty() || isStation(pl)) continue;
                        if (pl.urn.empty() && entry.contains("context_urn") && entry["context_urn"].is_string()) {
                            pl.urn = entry["context_urn"].get<std::string>();
                        }
                        const std::string key = makeKey(pl);
                        if (!key.empty() && seen.insert(key).second) {
                            cachePlaylist(pl);
                            merged.push_back(std::move(pl));
                        }
                    }
                }
            } catch (const std::exception& e) {
                if (outError) *outError = e.what();
            }
        }
    }
    return merged;
}

std::vector<core::Track> SoundCloudClient::hydrateTrackIds(const std::vector<int64_t>& ids) {
    std::vector<core::Track> hydrated;
    if (ids.empty()) {
        return hydrated;
    }
    constexpr size_t kBatchSize = 50;
    for (size_t offset = 0; offset < ids.size(); offset += kBatchSize) {
        const size_t end = std::min(ids.size(), offset + kBatchSize);
        std::string idList;
        for (size_t i = offset; i < end; ++i) {
            if (i > offset) idList += ",";
            idList += std::to_string(ids[i]);
        }
        const auto resp = apiGet("/tracks?ids=" + idList);
        if (!resp.ok()) {
            continue;
        }
        try {
            const auto arr = nlohmann::json::parse(resp.body);
            if (arr.is_array()) {
                for (const auto& item : arr) {
                    core::Track t = core::parseTrackJson(item);
                    if (t.id > 0 && !t.title.empty()) {
                        hydrated.push_back(std::move(t));
                    }
                }
            }
        } catch (...) {
        }
    }
    return hydrated;
}

std::optional<core::Track> SoundCloudClient::fetchTrackDetail(
    int64_t trackId,
    const std::atomic<bool>* cancelFlag) {
    const auto resp = apiGet("/tracks/" + std::to_string(trackId), true, cancelFlag);
    if (!resp.ok()) {
        return std::nullopt;
    }
    try {
        core::Track t = core::parseTrackJson(nlohmann::json::parse(resp.body));
        if (t.id > 0) {
            if (likedIdsLoaded_.load()) {
                std::scoped_lock lock(likesMutex_);
                t.liked = likedTrackIds_.contains(t.id);
            }
            return t;
        }
    } catch (...) {
    }
    return std::nullopt;
}

std::optional<core::Playlist> SoundCloudClient::fetchPlaylistDetail(
    int64_t playlistId,
    std::string_view urn,
    std::string* outError,
    std::string_view permalinkHint) {
    if (!urn.empty() && urn.rfind("local:custom_mix:", 0) == 0) {
        if (outError) *outError = "Local custom mix must be opened locally";
        return std::nullopt;
    }

    std::string endpoint;
    const bool isSystemPlaylist = !urn.empty() && urn.find("system-playlists") != std::string_view::npos;
    if (isSystemPlaylist) {
        endpoint = "/system-playlists/" + HttpClient::urlEncode(urn);
    } else if (playlistId > 0) {
        endpoint = "/playlists/" + std::to_string(playlistId) + "?representation=full";
    } else if (!urn.empty()) {
        endpoint = "/playlists/" + HttpClient::urlEncode(urn);
    } else if (!permalinkHint.empty()) {
        endpoint = "/resolve?url=" + HttpClient::urlEncode(permalinkHint);
    } else {
        if (outError) *outError = "Invalid playlist identifier";
        return std::nullopt;
    }

    auto resp = apiGet(endpoint);
    if (!resp.ok() && isSystemPlaylist) {
        // Fallback 1: unencoded URN path or numeric playlist ID
        resp = apiGet("/system-playlists/" + std::string(urn));
        if (!resp.ok() && playlistId > 0) {
            resp = apiGet("/playlists/" + std::to_string(playlistId) + "?representation=full");
        }
    }
    if (!resp.ok() && (!permalinkHint.empty() || isSystemPlaylist)) {
        // Fallback 2: resolve via web discover/sets URL or permalink_url
        std::string resolveUrlStr(permalinkHint);
        if (resolveUrlStr.empty() && isSystemPlaylist) {
            constexpr std::string_view kPrefix = "soundcloud:system-playlists:";
            if (urn.rfind(kPrefix, 0) == 0) {
                resolveUrlStr = "https://soundcloud.com/discover/sets/" + std::string(urn.substr(kPrefix.size()));
            }
        }
        if (!resolveUrlStr.empty()) {
            const auto resolvedResp = apiGet("/resolve?url=" + HttpClient::urlEncode(resolveUrlStr));
            if (resolvedResp.ok()) {
                resp = resolvedResp;
            }
        }
    }
    if (!resp.ok()) {
        // Fallback 3: return cached playlist if tracks were already hydrated
        if (auto cachedPl = getCachedPlaylist(playlistId, urn)) {
            if (!cachedPl->tracks.empty()) {
                return cachedPl;
            }
        }
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return std::nullopt;
    }

    try {
        core::Playlist pl = core::parsePlaylistJson(nlohmann::json::parse(resp.body));
        if (!pl.stubTrackIds.empty()) {
            auto fullTracks = hydrateTrackIds(pl.stubTrackIds);
            for (auto& existing : pl.tracks) {
                if (existing.isStub()) {
                    auto it = std::find_if(fullTracks.begin(), fullTracks.end(), [&existing](const core::Track& ft) {
                        return ft.id == existing.id;
                    });
                    if (it != fullTracks.end()) {
                        existing = *it;
                    }
                }
            }
            pl.tracks.erase(
                std::remove_if(pl.tracks.begin(), pl.tracks.end(), [](const core::Track& t) { return t.isStub(); }),
                pl.tracks.end());
            pl.stubTrackIds.clear();
        }
        applyLikedFlags(pl);
        cachePlaylist(pl);
        return pl;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return std::nullopt;
    }
}

UserDetailData SoundCloudClient::fetchUserDetail(int64_t userId) {
    UserDetailData data;
    const auto userResp = apiGet("/users/" + std::to_string(userId));
    if (!userResp.ok()) {
        data.error = userResp.error.empty() ? ("HTTP " + std::to_string(userResp.statusCode)) : userResp.error;
        return data;
    }
    try {
        data.user = core::parseUserJson(nlohmann::json::parse(userResp.body));
        data.user.followed = isArtistFollowedLocal(data.user.id);
    } catch (const std::exception& e) {
        data.error = e.what();
        return data;
    }

    const auto tracksResp = apiGet("/users/" + std::to_string(userId) + "/tracks?limit=30");
    if (tracksResp.ok()) {
        try {
            auto fc = core::parseCollectionJson(nlohmann::json::parse(tracksResp.body), "track");
            data.tracks = std::move(fc.tracks);
            applyLikedFlags(data.tracks);
        } catch (...) {
        }
    }

    const auto plResp = apiGet("/users/" + std::to_string(userId) + "/playlists?limit=20");
    if (plResp.ok()) {
        try {
            auto fc = core::parseCollectionJson(nlohmann::json::parse(plResp.body), "playlist");
            data.playlists = std::move(fc.playlists);
            for (auto& pl : data.playlists) {
                applyLikedFlags(pl);
            }
        } catch (...) {
        }
    }
    return data;
}

std::vector<core::Track> SoundCloudClient::fetchRelatedTracks(int64_t trackId, std::string* outError) {
    const auto resp = apiGet("/tracks/" + std::to_string(trackId) + "/related?limit=30");
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        auto fc = core::parseCollectionJson(nlohmann::json::parse(resp.body), "track");
        applyLikedFlags(fc.tracks);
        cacheTracks(fc.tracks);
        return fc.tracks;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

core::CommentCollection SoundCloudClient::fetchTrackComments(
    int64_t trackId,
    std::string_view nextHref,
    std::string* outError) {
    const std::string endpoint = nextHref.empty()
                                     ? ("/tracks/" + std::to_string(trackId) + "/comments?limit=40&threaded=0")
                                     : std::string(nextHref);
    const auto resp = apiGet(endpoint);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        return core::parseCommentsJson(nlohmann::json::parse(resp.body));
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

core::FeedCollection SoundCloudClient::search(
    std::string_view query,
    std::string_view category,
    std::string_view nextHref,
    std::string* outError) {
    std::string endpoint;
    std::string kindHint = "track";
    if (!nextHref.empty()) {
        endpoint = std::string(nextHref);
    } else {
        const std::string encodedQ = HttpClient::urlEncode(query);
        if (category == "playlists") {
            endpoint = "/search/playlists?q=" + encodedQ + "&limit=24";
            kindHint = "playlist";
        } else if (category == "albums") {
            endpoint = "/search/albums?q=" + encodedQ + "&limit=24";
            kindHint = "playlist";
        } else if (category == "users") {
            endpoint = "/search/users?q=" + encodedQ + "&limit=24";
            kindHint = "user";
        } else if (category == "all") {
            endpoint = "/search?q=" + encodedQ + "&limit=30";
            kindHint = {};
        } else {
            endpoint = "/search/tracks?q=" + encodedQ + "&limit=30";
            kindHint = "track";
        }
    }

    const auto resp = apiGet(endpoint);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        auto fc = core::parseCollectionJson(nlohmann::json::parse(resp.body), kindHint);
        applyLikedFlags(fc.tracks);
        return fc;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

std::vector<std::string> SoundCloudClient::searchSuggestions(
    std::string_view query,
    size_t limit,
    std::string* outError) {
    const std::string q = std::string(query);
    if (q.empty() || limit == 0) return {};
    const std::string endpoint = "/search/queries?q=" + HttpClient::urlEncode(q) + "&limit=10&offset=0";
    const auto resp = apiGet(endpoint);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return {};
    }
    try {
        const auto j = nlohmann::json::parse(resp.body);
        std::vector<std::string> out;
        if (!j.is_object() || !j.contains("collection") || !j["collection"].is_array()) return out;
        std::unordered_set<std::string> seen;
        for (const auto& item : j["collection"]) {
            std::string text;
            if (item.is_string()) {
                text = item.get<std::string>();
            } else if (item.is_object()) {
                if (item.contains("query") && item["query"].is_string()) {
                    text = item["query"].get<std::string>();
                } else if (item.contains("output") && item["output"].is_string()) {
                    text = item["output"].get<std::string>();
                }
            }
            const size_t first = text.find_first_not_of(" \t\r\n");
            if (first == std::string::npos) continue;
            const size_t last = text.find_last_not_of(" \t\r\n");
            text = text.substr(first, last - first + 1);
            if (text.empty()) continue;
            std::string key;
            key.reserve(text.size());
            for (char ch : text) {
                const unsigned char c = static_cast<unsigned char>(ch);
                key.push_back((c >= 'A' && c <= 'Z') ? static_cast<char>(c + 32) : ch);
            }
            if (!seen.insert(key).second) continue;
            out.push_back(std::move(text));
            if (out.size() >= limit) break;
        }
        return out;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return {};
    }
}

TasteProfileSnapshot SoundCloudClient::currentTasteProfile() const {
    return sessionStore_.loadTasteProfile();
}

bool SoundCloudClient::isTasteRefreshDue(int64_t maxAgeSec) const {
    return sessionStore_.isTasteRefreshDue(maxAgeSec);
}

TasteProfileSnapshot SoundCloudClient::refreshTasteProfile(bool forceRefresh) {
    TasteProfileSnapshot existing = sessionStore_.loadTasteProfile();
    if (!forceRefresh && !sessionStore_.isTasteRefreshDue(kTasteRefreshIntervalSec) &&
        (!existing.seedTrackIds.empty() || !existing.artistNames.empty())) {
        return existing;
    }

    std::unordered_set<int64_t> disliked;
    std::unordered_set<int64_t> dislikedArtistIds;
    for (int64_t did : dislikedTrackIdsSnapshot()) {
        disliked.insert(did);
        if (auto dt = getCachedTrack(did)) {
            if (dt->artistId > 0) dislikedArtistIds.insert(dt->artistId);
        }
    }

    struct ArtistAffinity {
        std::string name;
        int64_t id = 0;
        int score = 0;
    };
    std::unordered_map<std::string, ArtistAffinity> artistAffinities;
    std::unordered_map<std::string, int> genreScores;
    std::unordered_map<int64_t, int> seedScores;

    auto recordTasteTrack = [&](const core::Track& t, int weight) {
        if (t.id <= 0 || disliked.contains(t.id)) return;
        const int penalty = (t.artistId > 0 && dislikedArtistIds.contains(t.artistId)) ? -3 : 0;
        const int effWeight = std::max(1, weight + penalty);
        seedScores[t.id] += effWeight;
        if (!t.artistName.empty()) {
            const std::string aKey = normalizeArtistKey(t);
            auto& entry = artistAffinities[aKey];
            if (entry.name.empty()) entry.name = t.artistName;
            if (entry.id <= 0 && t.artistId > 0) entry.id = t.artistId;
            entry.score += effWeight;
        }
        if (!t.genre.empty() && t.genre.size() <= 40) {
            genreScores[t.genre] += effWeight;
        }
    };

    // 1) Listening stats (strongest cumulative signal)
    const auto stats = sessionStore_.loadStats();
    for (const auto& st : stats.topTracks) {
        recordTasteTrack(st.track, std::clamp(static_cast<int>(st.playCount * 2), 2, 12));
    }
    for (const auto& ar : stats.topArtists) {
        if (!ar.artistName.empty()) {
            core::Track dummy;
            dummy.artistName = ar.artistName;
            dummy.artistId = ar.artistId;
            const std::string aKey = normalizeArtistKey(dummy);
            auto& entry = artistAffinities[aKey];
            if (entry.name.empty()) entry.name = ar.artistName;
            if (entry.id <= 0 && ar.artistId > 0) entry.id = ar.artistId;
            entry.score += std::clamp(static_cast<int>(ar.playCount * 2), 2, 14);
        }
    }

    // 2) Local play history weighted by recency
    const auto localHist = sessionStore_.loadLocalHistory();
    for (size_t i = 0; i < localHist.size() && i < 40; ++i) {
        const int recencyWeight = (i < 8) ? 4 : ((i < 20) ? 2 : 1);
        recordTasteTrack(localHist[i], recencyWeight);
    }

    // 3) User's saved & recent custom mix seeds explicitly capture music taste
    const auto customMixes = sessionStore_.loadCustomMixes();
    for (size_t i = 0; i < customMixes.savedMixes.size() && i < 12; ++i) {
        for (const auto& s : customMixes.savedMixes[i].seeds) {
            recordTasteTrack(s, 4);
        }
    }
    for (size_t i = 0; i < customMixes.mixHistory.size() && i < 6; ++i) {
        for (const auto& s : customMixes.mixHistory[i].seeds) {
            recordTasteTrack(s, 2);
        }
    }

    // 4) Cloud SoundCloud Likes + Play History
    if (hasAuthToken()) {
        int64_t uid = meUserId_.load();
        if (uid <= 0) {
            if (const auto me = fetchMe()) uid = me->id;
        }
        if (uid > 0) {
            const auto likesResp = apiGet("/users/" + std::to_string(uid) + "/track_likes?limit=50");
            if (likesResp.ok()) {
                try {
                    auto likedFc = core::parseCollectionJson(nlohmann::json::parse(likesResp.body), "track");
                    cacheTracks(likedFc.tracks);
                    for (size_t i = 0; i < likedFc.tracks.size(); ++i) {
                        recordTasteTrack(likedFc.tracks[i], i < 15 ? 4 : 3);
                    }
                } catch (...) {
                }
            }
        }
        const auto histResp = apiGet("/me/play-history/tracks?limit=30");
        if (histResp.ok()) {
            try {
                auto hFc = core::parseCollectionJson(nlohmann::json::parse(histResp.body), "track");
                cacheTracks(hFc.tracks);
                for (size_t i = 0; i < hFc.tracks.size(); ++i) {
                    recordTasteTrack(hFc.tracks[i], i < 10 ? 3 : 2);
                }
            } catch (...) {
            }
        }
        if (!likedIdsLoaded_.load()) {
            refreshLikedIds();
        }
        if (!followedIdsLoaded_.load()) {
            refreshFollowedArtistIds();
        }
    }

    TasteProfileSnapshot snap;
    snap.updatedAtSec = nowEpochSec();

    std::vector<std::pair<int64_t, int>> rankedSeeds(seedScores.begin(), seedScores.end());
    std::sort(rankedSeeds.begin(), rankedSeeds.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    std::unordered_map<std::string, size_t> tasteSeedArtistCounts;
    for (size_t passCap = 1; passCap <= 2 && snap.seedTrackIds.size() < 12; ++passCap) {
        for (const auto& [tid, sc] : rankedSeeds) {
            if (snap.seedTrackIds.size() >= 12) break;
            if (std::find(snap.seedTrackIds.begin(), snap.seedTrackIds.end(), tid) != snap.seedTrackIds.end()) {
                continue;
            }
            std::string artKey;
            if (auto cached = getCachedTrack(tid)) {
                artKey = normalizeArtistKey(*cached);
            }
            if (!artKey.empty() && tasteSeedArtistCounts[artKey] >= passCap) {
                continue;
            }
            snap.seedTrackIds.push_back(tid);
            if (!artKey.empty()) tasteSeedArtistCounts[artKey] += 1;
        }
    }

    std::vector<ArtistAffinity> rankedArtists;
    rankedArtists.reserve(artistAffinities.size());
    for (const auto& kv : artistAffinities) {
        if (!kv.second.name.empty() && !dislikedArtistIds.contains(kv.second.id)) {
            rankedArtists.push_back(kv.second);
        }
    }
    std::sort(rankedArtists.begin(), rankedArtists.end(), [](const ArtistAffinity& a, const ArtistAffinity& b) {
        return a.score > b.score;
    });
    for (size_t i = 0; i < rankedArtists.size() && snap.artistNames.size() < 8; ++i) {
        snap.artistNames.push_back(rankedArtists[i].name);
        if (rankedArtists[i].id > 0) {
            snap.artistIds.push_back(rankedArtists[i].id);
        }
    }

    std::vector<std::pair<std::string, int>> rankedGenres(genreScores.begin(), genreScores.end());
    std::sort(rankedGenres.begin(), rankedGenres.end(), [](const auto& a, const auto& b) {
        return a.second > b.second;
    });
    for (size_t i = 0; i < rankedGenres.size() && snap.genres.size() < 4; ++i) {
        snap.genres.push_back(rankedGenres[i].first);
    }

    (void)sessionStore_.saveTasteProfile(snap);
    return snap;
}

WaveBatch SoundCloudClient::fetchWaveBatch(
    const std::vector<int64_t>& excludeIds,
    int64_t seedTrackId,
    std::string* outError,
    bool forceRefresh,
    const std::string& waveMode) {
    const std::string effWaveMode =
        (waveMode == "discovery" || waveMode == "current") ? waveMode : "taste";
    WaveBatch batch;
    std::unordered_set<int64_t> excluded(excludeIds.begin(), excludeIds.end());
    for (int64_t did : sessionStore_.loadDislikedTrackIds()) {
        excluded.insert(did);
    }

    TasteProfileSnapshot taste = refreshTasteProfile(forceRefresh);

    std::vector<int64_t> seeds;
    std::unordered_set<int64_t> seenSeeds;
    std::vector<std::pair<core::Track, double>> weightedSeeds;
    std::unordered_set<int64_t> seenWeightedIds;
    std::unordered_set<std::string> excludeSongKeys;
    std::mt19937 rng(std::random_device{}());

    auto addWeightedTrack = [&](const core::Track& tr, double weight) {
        if (tr.id <= 0 || weight <= 0.0) return;
        const std::string sk = normalizedSongDedupKey(tr);
        if (sk.size() >= 4 && excluded.contains(tr.id)) {
            excludeSongKeys.insert(sk);
        }
        if (seenWeightedIds.insert(tr.id).second) {
            weightedSeeds.emplace_back(tr, weight);
        }
    };

    std::unordered_set<std::string> seedArtistsUsed;
    auto addSeed = [&](int64_t id, const std::optional<core::Track>& trOpt = std::nullopt) {
        if (id <= 0 || excluded.contains(id) || seenSeeds.contains(id)) return;
        std::string aKey;
        if (trOpt) {
            aKey = normalizeArtistKey(*trOpt);
        } else if (auto c = getCachedTrack(id)) {
            aKey = normalizeArtistKey(*c);
        }
        // Keep Wave seed pool diverse: at most 1 seed track per artist (except explicit seedTrackId first)
        if (!aKey.empty() && seeds.size() > 0 && !seedArtistsUsed.insert(aKey).second) {
            return;
        }
        seenSeeds.insert(id);
        seeds.push_back(id);
        if (!aKey.empty()) seedArtistsUsed.insert(aKey);
    };

    if (seedTrackId > 0) {
        std::optional<core::Track> seedTr = getCachedTrack(seedTrackId);
        if (!seedTr) {
            seedTr = fetchTrackDetail(seedTrackId);
            if (seedTr) cacheTracks({*seedTr});
        }
        if (seedTr) {
            addWeightedTrack(*seedTr, 6.0);
        }
        if (!excluded.contains(seedTrackId)) {
            addSeed(seedTrackId, seedTr);
        }
    }

    // Populate personal seed pool & rich tag centroid from refreshed taste snapshot
    if (!taste.seedTrackIds.empty()) {
        const double scale = (effWaveMode == "current" && seedTrackId > 0) ? 0.25 : 1.0;
        for (size_t i = 0; i < taste.seedTrackIds.size(); ++i) {
            if (auto cached = getCachedTrack(taste.seedTrackIds[i])) {
                addWeightedTrack(*cached, std::max(1.8, 4.2 - static_cast<double>(i) * 0.25) * scale);
            }
        }
        std::vector<int64_t> tasteSeeds = taste.seedTrackIds;
        if (tasteSeeds.size() > 3) {
            std::shuffle(tasteSeeds.begin() + 2, tasteSeeds.end(), rng);
        }
        for (size_t i = 0; i < tasteSeeds.size() && seeds.size() < 5; ++i) {
            addSeed(tasteSeeds[i]);
        }
        batch.basis = "likes_history";
    }

    for (size_t i = 0; i < taste.artistNames.size() && batch.tasteArtists.size() < 3; ++i) {
        batch.tasteArtists.push_back(taste.artistNames[i]);
    }
    for (size_t i = 0; i < taste.genres.size() && batch.tasteGenres.size() < 2; ++i) {
        batch.tasteGenres.push_back(taste.genres[i]);
    }

    // Blend live stats, local history & liked tracks into weighted taste centroid
    const auto stats = sessionStore_.loadStats();
    if (!stats.topTracks.empty()) {
        std::vector<core::Track> pool;
        for (size_t i = 0; i < stats.topTracks.size(); ++i) {
            const auto& st = stats.topTracks[i];
            if (st.track.id > 0) {
                addWeightedTrack(st.track, std::clamp(static_cast<double>(st.playCount) * 0.65, 1.5, 5.0));
                pool.push_back(st.track);
            }
        }
        if (seeds.size() < 5) {
            std::shuffle(pool.begin(), pool.end(), rng);
            for (size_t i = 0; i < pool.size() && seeds.size() < 5; ++i) {
                addSeed(pool[i].id, pool[i]);
            }
            if (batch.basis.empty() && !pool.empty()) batch.basis = "likes_history";
        }
    }

    auto localHist = sessionStore_.loadLocalHistory();
    if (!localHist.empty()) {
        for (size_t i = 0; i < localHist.size() && i < 14; ++i) {
            addWeightedTrack(localHist[i], i < 4 ? 3.5 : 1.8);
        }
        if (seeds.size() < 5) {
            std::shuffle(localHist.begin(), localHist.end(), rng);
            for (size_t i = 0; i < localHist.size() && seeds.size() < 5; ++i) {
                addSeed(localHist[i].id, localHist[i]);
            }
            if (batch.basis.empty()) batch.basis = "likes_history";
        }
    }

    std::unordered_map<int64_t, ScoredCandidateInput> candMap;
    auto ingestTrack = [&](const core::Track& tr, double sourceScore, bool countCoOcc) {
        if (tr.id <= 0 || !tr.isPlayable() || excluded.contains(tr.id)) return;
        auto it = candMap.find(tr.id);
        if (it == candMap.end()) {
            candMap.emplace(tr.id, ScoredCandidateInput{tr, 1, sourceScore});
        } else {
            if (countCoOcc) it->second.coOccurrence += 1;
            it->second.sourceBonus = std::max(it->second.sourceBonus, sourceScore);
        }
    };

    std::vector<int64_t> tasteArtistIds = taste.artistIds;
    if (hasAuthToken()) {
        auto allLikedIds = likedTrackIdsSnapshot();
        if (!allLikedIds.empty()) {
            for (size_t i = 0; i < allLikedIds.size() && i < 12; ++i) {
                if (auto tr = getCachedTrack(allLikedIds[i])) {
                    addWeightedTrack(*tr, 2.5);
                }
            }
            std::shuffle(allLikedIds.begin(), allLikedIds.end(), rng);
            for (size_t i = 0; i < allLikedIds.size() && seeds.size() < 6; ++i) {
                addSeed(allLikedIds[i]);
            }
            if (batch.basis.empty()) batch.basis = "likes_history";
        }
        auto followedIds = followedArtistIdsSnapshot();
        for (size_t i = 0; i < followedIds.size() && i < 6; ++i) {
            tasteArtistIds.push_back(followedIds[i]);
        }
    }

    // 1) Related tracks for personal seeds (preserving SoundCloud collaborative-filtering rank!)
    if (seeds.size() > 6) {
        std::shuffle(seeds.begin() + (seedTrackId > 0 ? 1 : 2), seeds.end(), rng);
        seeds.resize(6);
    }

    std::string lastErr;
    for (int64_t sid : seeds) {
        std::string relErr;
        auto rel = fetchRelatedTracks(sid, &relErr);
        if (!rel.empty()) {
            for (size_t ri = 0; ri < rel.size(); ++ri) {
                const double rankBonus = std::max(4.0, 26.0 - static_cast<double>(ri) * 0.65);
                ingestTrack(rel[ri], rankBonus, true);
            }
        } else if (!relErr.empty()) {
            lastErr = std::move(relErr);
        }
    }

    // 2) Fresh catalog tracks from top taste/followed artists (capped at 6 per artist across up to 4 diverse artists)
    if (!tasteArtistIds.empty()) {
        std::vector<int64_t> uniqueArtists;
        std::unordered_set<int64_t> seenArt;
        for (int64_t aid : tasteArtistIds) {
            if (aid > 0 && seenArt.insert(aid).second) {
                uniqueArtists.push_back(aid);
            }
        }
        if (uniqueArtists.size() > 4) {
            std::shuffle(uniqueArtists.begin() + 1, uniqueArtists.end(), rng);
        }
        const size_t artistTake = std::min<size_t>(uniqueArtists.size(), 4);
        for (size_t i = 0; i < artistTake; ++i) {
            const auto aResp = apiGet("/users/" + std::to_string(uniqueArtists[i]) + "/tracks?limit=6");
            if (!aResp.ok()) continue;
            try {
                auto aFc = core::parseCollectionJson(nlohmann::json::parse(aResp.body), "track");
                for (const auto& t : aFc.tracks) {
                    ingestTrack(t, 12.0, false);
                }
                if (batch.basis.empty() && !aFc.tracks.empty()) batch.basis = "following";
            } catch (...) {
            }
        }
    }

    // 3) Fallback to mixes / stream / charts when personal seeds or candidate diversity need depth
    if (seeds.size() < 2 || candMap.size() < 40) {
        const auto discover = fetchDiscover(forceRefresh && seeds.empty());
        if (!discover.mixSections.empty()) {
            std::vector<core::Playlist> mixPool;
            for (const auto& sec : discover.mixSections) {
                for (const auto& pl : sec.items) {
                    if (pl.id > 0 || !pl.urn.empty()) mixPool.push_back(pl);
                }
            }
            if (!mixPool.empty()) {
                std::shuffle(mixPool.begin(), mixPool.end(), rng);
                if (auto pl = fetchPlaylistDetail(mixPool.front().id, mixPool.front().urn, nullptr, mixPool.front().permalinkUrl)) {
                    for (size_t mi = 0; mi < pl->tracks.size(); ++mi) {
                        if (mi < 2) addWeightedTrack(pl->tracks[mi], 2.0);
                        ingestTrack(pl->tracks[mi], 14.0, true);
                    }
                    if (batch.basis.empty()) batch.basis = "mixes";
                }
            }
        }
        if (seeds.empty() && !discover.chartTracks.empty()) {
            for (const auto& ct : discover.chartTracks) {
                ingestTrack(ct, 10.0, false);
            }
            if (batch.basis.empty()) batch.basis = "charts";
        }
    }

    if (hasAuthToken() && candMap.size() < 40) {
        std::string streamErr;
        auto subFeed = fetchStream({}, &streamErr, false);
        const double subBonus = weightedSeeds.empty() ? 13.0 : 7.0;
        for (size_t i = 0; i < subFeed.tracks.size() && i < 16; ++i) {
            ingestTrack(subFeed.tracks[i], subBonus, false);
        }
        if (batch.basis.empty() && !subFeed.tracks.empty()) batch.basis = "following";
    }

    if (batch.basis.empty()) {
        batch.basis = seeds.empty() ? "charts" : "likes_history";
    }

    // Populate top subgenres/tags if genre label list was sparse
    if (batch.tasteGenres.empty() && !weightedSeeds.empty()) {
        const TasteCentroid c = buildCentroidFromTracks(weightedSeeds);
        std::vector<std::pair<std::string, double>> subs(c.subgenreWeights.begin(), c.subgenreWeights.end());
        std::sort(subs.begin(), subs.end(), [](const auto& a, const auto& b) { return a.second > b.second; });
        for (size_t i = 0; i < subs.size() && batch.tasteGenres.size() < 2; ++i) {
            batch.tasteGenres.push_back(subs[i].first);
        }
    }

    std::vector<ScoredCandidateInput> pool;
    pool.reserve(candMap.size());
    if (effWaveMode == "discovery") {
        std::vector<ScoredCandidateInput> unlikedPool;
        unlikedPool.reserve(candMap.size());
        for (auto& kv : candMap) {
            if (!isTrackLikedLocal(kv.second.track.id)) {
                unlikedPool.push_back(kv.second);
            }
        }
        if (unlikedPool.size() >= 14) {
            pool = std::move(unlikedPool);
        } else {
            for (auto& kv : candMap) {
                pool.push_back(std::move(kv.second));
            }
        }
    } else {
        for (auto& kv : candMap) {
            pool.push_back(std::move(kv.second));
        }
    }

    constexpr size_t kBatchTarget = 25;
    const double waveJitter =
        effWaveMode == "discovery"
            ? (forceRefresh ? 3.6 : 2.2)
            : (effWaveMode == "current" ? (forceRefresh ? 1.6 : 0.8) : (forceRefresh ? 2.8 : 1.5));
    const size_t waveCooldown = effWaveMode == "discovery" ? 7 : (effWaveMode == "current" ? 4 : 5);
    const double waveSeedAdjust = effWaveMode == "discovery" ? -22.0 : (effWaveMode == "current" ? -14.0 : -8.0);
    const size_t waveMaxSeedArtist = effWaveMode == "discovery" ? 1 : 2;
    batch.tracks = rankSimilarCandidates(
        weightedSeeds,
        std::move(pool),
        excluded,
        excludeSongKeys,
        kBatchTarget,
        effWaveMode == "discovery" ? 1 : 2,
        waveJitter,
        waveCooldown,
        waveSeedAdjust,
        waveMaxSeedArtist);

    if (batch.tracks.empty() && !lastErr.empty()) {
        batch.error = lastErr;
        if (outError) *outError = lastErr;
    } else {
        applyLikedFlags(batch.tracks);
        cacheTracks(batch.tracks);
    }
    return batch;
}

TrackMixBuildResult SoundCloudClient::buildTrackStyleMix(
    const std::vector<int64_t>& seedTrackIds,
    std::string_view query,
    size_t targetCount,
    const std::vector<int64_t>& excludeTrackIds,
    bool shuffleOrder) {
    TrackMixBuildResult result;
    const size_t clampedTarget = std::clamp<size_t>(targetCount, 8, 80);
    std::string cleanQuery(query);
    while (!cleanQuery.empty() && std::isspace(static_cast<unsigned char>(cleanQuery.front()))) {
        cleanQuery.erase(cleanQuery.begin());
    }
    while (!cleanQuery.empty() && std::isspace(static_cast<unsigned char>(cleanQuery.back()))) {
        cleanQuery.pop_back();
    }
    result.resolvedQuery = cleanQuery;

    std::unordered_set<int64_t> seenSeeds;
    auto pushSeedTrack = [&](const core::Track& tr) {
        if (tr.id > 0 && tr.isPlayable() && seenSeeds.insert(tr.id).second) {
            result.seeds.push_back(tr);
        }
    };

    for (int64_t sid : seedTrackIds) {
        if (sid <= 0 || result.seeds.size() >= 12) continue;
        if (auto cached = getCachedTrack(sid)) {
            pushSeedTrack(*cached);
        } else if (auto detail = fetchTrackDetail(sid)) {
            pushSeedTrack(*detail);
        }
    }

    std::vector<core::Track> searchBucket;
    if (!cleanQuery.empty()) {
        std::string searchErr;
        const std::string strippedQ = extractCleanMixQuery(cleanQuery, "");
        const std::string effQ = !strippedQ.empty() ? strippedQ : cleanQuery;
        const auto fc = search(effQ, "tracks", "", &searchErr);
        for (const auto& t : fc.tracks) {
            if (t.id > 0 && t.isPlayable()) {
                searchBucket.push_back(t);
            }
        }
        if (searchBucket.empty() && !searchErr.empty()) {
            result.error = searchErr;
        }
        if (result.seeds.empty()) {
            std::vector<core::Track> pool = searchBucket;
            const auto localHist = sessionStore_.loadLocalHistory();
            const std::string lowerQ = toLowerUtf8Copy(effQ);
            for (const auto& ht : localHist) {
                const std::string hay = toLowerUtf8Copy(ht.title + " " + ht.artistName);
                if (ht.id > 0 && ht.isPlayable() && hay.find(lowerQ) != std::string::npos) {
                    pool.push_back(ht);
                }
            }
            if (!pool.empty()) {
                size_t topLimit = std::min<size_t>(pool.size(), 8);
                auto bestIt = std::max_element(pool.begin(), pool.begin() + static_cast<std::ptrdiff_t>(topLimit),
                    [](const core::Track& a, const core::Track& b) {
                        const bool aClean = !isNoisyMixCandidate(a);
                        const bool bClean = !isNoisyMixCandidate(b);
                        if (aClean != bClean) return !aClean;
                        return a.playbackCount < b.playbackCount;
                    });
                pushSeedTrack(*bestIt);
            }
        }
    }

    if (result.seeds.empty() && searchBucket.empty()) {
        if (result.error.empty()) {
            result.error = "No matching seed track found";
        }
        return result;
    }

    std::unordered_set<int64_t> pickedIds;
    std::unordered_set<std::string> seedSongKeys;
    for (int64_t did : dislikedTrackIdsSnapshot()) {
        pickedIds.insert(did);
    }
    for (int64_t eid : excludeTrackIds) {
        if (eid > 0) pickedIds.insert(eid);
    }

    std::vector<core::Track> affinitySeeds = result.seeds;
    std::vector<std::pair<core::Track, double>> weightedSeeds;
    std::unordered_set<int64_t> canonicalSeedArtistIds;

    for (const auto& s : result.seeds) {
        pickedIds.insert(s.id);
        const std::string sk = normalizedSongDedupKey(s);
        if (sk.size() >= 4) seedSongKeys.insert(sk);
        weightedSeeds.emplace_back(s, 1.0);

        const std::string lowerSeed = toLowerUtf8Copy(s.title + " " + s.tagList);
        const bool seedSlowed = lowerSeed.find("slowed") != std::string::npos || lowerSeed.find("chopped") != std::string::npos;
        const bool seedSped = lowerSeed.find("sped up") != std::string::npos || lowerSeed.find("nightcore") != std::string::npos;

        const std::string cleanSeedQ = extractCleanMixQuery(s.title, s.artistName);
        const bool looksReupload = isNoisyMixCandidate(s, seedSlowed, seedSped) ||
                                   (!cleanSeedQ.empty() && toLowerUtf8Copy(cleanSeedQ) != toLowerUtf8Copy(s.title)) ||
                                   s.playbackCount < 80000;
        if (looksReupload && !cleanSeedQ.empty()) {
            const auto canonFc = search(cleanSeedQ, "tracks", "", nullptr);
            core::Track bestCanon;
            for (const auto& c : canonFc.tracks) {
                if (c.id <= 0 || !c.isPlayable() || c.id == s.id || isNoisyMixCandidate(c, seedSlowed, seedSped)) continue;
                const std::string cSk = normalizedSongDedupKey(c);
                const bool sameSong = (!sk.empty() && cSk == sk) ||
                                      (!cSk.empty() && (sk.find(cSk) != std::string::npos || cSk.find(sk) != std::string::npos));
                if (sameSong || c.playbackCount > bestCanon.playbackCount) {
                    if (bestCanon.id == 0 || c.playbackCount > bestCanon.playbackCount) {
                        bestCanon = c;
                    }
                }
            }
            if (bestCanon.id > 0) {
                pickedIds.insert(bestCanon.id);
                if (!normalizedSongDedupKey(bestCanon).empty()) {
                    seedSongKeys.insert(normalizedSongDedupKey(bestCanon));
                }
                if (seenSeeds.insert(bestCanon.id).second) {
                    affinitySeeds.push_back(bestCanon);
                    weightedSeeds.emplace_back(bestCanon, 0.85);
                }
                if (bestCanon.artistId > 0) {
                    canonicalSeedArtistIds.insert(bestCanon.artistId);
                }
            }
        } else if (s.artistId > 0) {
            canonicalSeedArtistIds.insert(s.artistId);
        }
    }

    std::unordered_map<int64_t, ScoredCandidateInput> candMap;
    auto ingestCand = [&](const core::Track& t, double bonus, bool bumpCoOcc) {
        if (t.id <= 0 || !t.isPlayable() || pickedIds.contains(t.id)) return;
        auto it = candMap.find(t.id);
        if (it == candMap.end()) {
            candMap.emplace(t.id, ScoredCandidateInput{t, 1, bonus});
        } else {
            if (bumpCoOcc) it->second.coOccurrence += 1;
            it->second.sourceBonus = std::max(it->second.sourceBonus, bonus);
        }
    };

    // 1) First-hop related tracks across ALL seed tracks with preserved collaborative rank + co-occurrence voting
    std::string relErr;
    for (const auto& s : affinitySeeds) {
        auto rel = fetchRelatedTracks(s.id, &relErr);
        for (size_t ri = 0; ri < rel.size(); ++ri) {
            const double rankBonus = std::max(6.0, 30.0 - static_cast<double>(ri) * 0.65);
            ingestCand(rel[ri], rankBonus, true);
        }
    }

    // 2) Second-hop expansion strictly from diverse non-seed peer artists to broaden artist diversity
    if (!candMap.empty()) {
        std::vector<ScoredCandidateInput> hop1Pool;
        hop1Pool.reserve(candMap.size());
        for (const auto& kv : candMap) hop1Pool.push_back(kv.second);
        auto topHubs = rankSimilarCandidates(
            weightedSeeds,
            std::move(hop1Pool),
            pickedIds,
            seedSongKeys,
            7,
            1,
            0.0,
            2,
            -24.0,
            0);
        const size_t hopLimit = std::min<size_t>(topHubs.size(), 7);
        for (size_t i = 0; i < hopLimit; ++i) {
            auto hop2 = fetchRelatedTracks(topHubs[i].id);
            for (size_t ri = 0; ri < hop2.size(); ++ri) {
                const double rankBonus = std::max(3.0, 20.0 - static_cast<double>(ri) * 0.45);
                ingestCand(hop2[ri], rankBonus, true);
            }
        }

        // 3) Expand top distinct peer artists discovered via collaborative filtering instead of dumping seed artist's discography
        std::vector<int64_t> peerArtistIds;
        std::unordered_set<int64_t> seenPeers(canonicalSeedArtistIds.begin(), canonicalSeedArtistIds.end());
        for (const auto& hub : topHubs) {
            if (hub.artistId > 0 && seenPeers.insert(hub.artistId).second) {
                peerArtistIds.push_back(hub.artistId);
                if (peerArtistIds.size() >= 4) break;
            }
        }
        for (int64_t paid : peerArtistIds) {
            const auto aResp = apiGet("/users/" + std::to_string(paid) + "/tracks?limit=6");
            if (!aResp.ok()) continue;
            try {
                auto aFc = core::parseCollectionJson(nlohmann::json::parse(aResp.body), "track");
                for (const auto& t : aFc.tracks) {
                    ingestCand(t, 12.0, false);
                }
            } catch (...) {
            }
        }
    }

    // Light canonical seed artist supplement (at most 4 tracks, never 15!)
    for (int64_t aid : canonicalSeedArtistIds) {
        const auto aResp = apiGet("/users/" + std::to_string(aid) + "/tracks?limit=4");
        if (!aResp.ok()) continue;
        try {
            auto aFc = core::parseCollectionJson(nlohmann::json::parse(aResp.body), "track");
            for (const auto& t : aFc.tracks) {
                ingestCand(t, 8.0, false);
            }
        } catch (...) {
        }
    }

    // 4) Supplement with query search & top extracted tag search when candidate pool needs extra depth
    for (const auto& st : searchBucket) {
        ingestCand(st, 8.0, false);
    }
    if (candMap.size() < clampedTarget * 2 && !weightedSeeds.empty()) {
        const TasteCentroid c = buildCentroidFromTracks(weightedSeeds);
        static const std::unordered_set<std::string> kGenericStopTags{
            "music", "remix", "free", "beat", "beats", "type", "prod", "slowed",
            "reverb", "sped", "speed", "audio", "song", "track", "original",
            "sound", "soundcloud", "bass", "boosted", "russian", "russia",
            "2022", "2023", "2024", "2025", "2026", "live", "edit", "bootleg",
            "cover", "demo", "leak", "instrumental", "acapella"
        };
        std::string bestTag;
        double bestTagW = 0.0;
        for (const auto& kv : c.tagWeights) {
            if (kv.second > bestTagW && kv.first.size() >= 4 && !kGenericStopTags.contains(kv.first)) {
                bestTagW = kv.second;
                bestTag = kv.first;
            }
        }
        if (!bestTag.empty()) {
            const auto tFc = search(bestTag, "tracks", "", nullptr);
            for (const auto& t : tFc.tracks) {
                ingestCand(t, 10.0, false);
            }
        }
    }

    if (candMap.empty()) {
        result.error = relErr.empty() ? "No similar tracks found" : relErr;
        return result;
    }

    std::vector<ScoredCandidateInput> finalPool;
    finalPool.reserve(candMap.size());
    for (auto& kv : candMap) finalPool.push_back(std::move(kv.second));

    result.tracks = rankSimilarCandidates(
        weightedSeeds,
        std::move(finalPool),
        pickedIds,
        seedSongKeys,
        clampedTarget,
        2,
        shuffleOrder ? 2.8 : 0.0,
        5,
        -14.0,
        2);

    if (result.tracks.empty()) {
        result.error = relErr.empty() ? "No similar tracks found" : relErr;
        return result;
    }

    applyLikedFlags(result.seeds);
    applyLikedFlags(result.tracks);
    cacheTracks(result.seeds);
    cacheTracks(result.tracks);
    return result;
}

bool SoundCloudClient::setTrackLike(int64_t meUserId, int64_t trackId, bool like, std::string* outError) {
    if (!hasAuthToken() || meUserId <= 0) {
        if (outError) *outError = "Sign in required";
        return false;
    }
    if (!ensureClientId(false)) {
        if (outError) *outError = "Missing client_id";
        return false;
    }
    const std::string url = appendClientId(
        "/users/" + std::to_string(meUserId) + "/track_likes/" + std::to_string(trackId));
    auto headers = buildApiHeaders(true);
    headers["Content-Type"] = "application/json";
    const auto resp = http_.request(like ? "PUT" : "DELETE", url, headers, like ? "{}" : "");
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return false;
    }
    {
        std::scoped_lock lock(likesMutex_);
        if (like) {
            likedTrackIds_.insert(trackId);
        } else {
            likedTrackIds_.erase(trackId);
        }
    }
    return true;
}

ResolvedStream SoundCloudClient::resolveStream(
    const core::Track& track,
    const std::atomic<bool>* cancelFlag,
    bool allowLocalOffline) {
    ResolvedStream res;
    if (allowLocalOffline && track.id > 0) {
        if (auto offline = sessionStore_.findOfflineTrack(track.id)) {
            res.url = offline->localPath;
            res.protocol = "file";
            res.mimeType = (offline->format == "m4a") ? "audio/mp4" : "audio/mpeg";
            res.isSnipped = false;
            return res;
        }
    }
    if (track.policy == "BLOCK" || track.transcodings.empty()) {
        res.error = "Track is unavailable for playback";
        return res;
    }

    auto pickScore = [](const core::Transcoding& tc) -> int {
        const bool isMp3 = tc.mimeType.find("audio/mpeg") != std::string::npos &&
                           tc.mimeType.find("mpegurl") == std::string::npos;
        const bool isMp4 = tc.mimeType.find("audio/mp4") != std::string::npos;
        const bool isProgressive = tc.protocol == "progressive";
        const bool isHls = tc.protocol == "hls";

        int score = 0;
        if (isProgressive && isMp3) score = 100;
        else if (isHls && isMp3) score = 90;
        else if (isHls && isMp4) score = 80;
        else if (isProgressive) score = 60;
        else score = 10;

        // Avoid encrypted/unsupported abr_sq if direct mp3/aac is available
        if (tc.preset == "abr_sq") score -= 50;
        if (tc.snipped) score -= 5;
        return score;
    };

    std::vector<std::pair<int, const core::Transcoding*>> candidates;
    candidates.reserve(track.transcodings.size());
    for (const auto& tc : track.transcodings) {
        const int s = pickScore(tc);
        if (s >= 20 && !tc.url.empty()) {
            candidates.emplace_back(s, &tc);
        }
    }
    if (candidates.empty()) {
        res.error = "No compatible MP3 or AAC stream available for this track";
        return res;
    }
    std::stable_sort(candidates.begin(), candidates.end(), [](const auto& a, const auto& b) {
        return a.first > b.first;
    });

    std::string lastErr;
    for (const auto& [score, tc] : candidates) {
        if (cancelFlag && cancelFlag->load(std::memory_order_relaxed)) {
            res.error = "Cancelled";
            return res;
        }
        std::string reqUrl = tc->url;
        if (!track.trackAuthorization.empty()) {
            reqUrl += (reqUrl.find('?') == std::string::npos) ? "?" : "&";
            reqUrl += "track_authorization=" + HttpClient::urlEncode(track.trackAuthorization);
        }

        const auto resp = apiGet(reqUrl, true, cancelFlag);
        if (!resp.ok()) {
            lastErr = resp.error.empty() ? ("Stream resolve HTTP " + std::to_string(resp.statusCode)) : resp.error;
            continue;
        }
        try {
            const auto j = nlohmann::json::parse(resp.body);
            const std::string resolvedUrl = j.value("url", "");
            if (!resolvedUrl.empty()) {
                res.url = resolvedUrl;
                res.protocol = tc->protocol;
                res.mimeType = tc->mimeType;
                res.isSnipped = tc->snipped;
                res.error.clear();
                return res;
            }
            lastErr = "Resolved stream URL is empty";
        } catch (const std::exception& e) {
            lastErr = e.what();
        }
    }
    res.error = lastErr.empty() ? "No compatible stream URL resolved" : lastErr;
    return res;
}

core::WaveformData SoundCloudClient::fetchWaveform(
    std::string_view waveformUrl,
    const std::atomic<bool>* cancelFlag,
    int targetBars) {
    if (waveformUrl.empty()) {
        return {};
    }
    const std::string cacheKey = "wave:" + std::string(waveformUrl);
    if (const auto cached = cache_.getText(cacheKey, std::chrono::hours(24 * 7))) {
        try {
            return core::parseWaveformJson(nlohmann::json::parse(*cached), targetBars);
        } catch (...) {
        }
    }
    const auto resp = http_.get(waveformUrl, {{"Accept", "application/json"}}, cancelFlag);
    if (!resp.ok()) {
        return {};
    }
    try {
        const auto j = nlohmann::json::parse(resp.body);
        cache_.putText(cacheKey, resp.body);
        return core::parseWaveformJson(j, targetBars);
    } catch (...) {
        return {};
    }
}

void SoundCloudClient::recordMixPlay(const core::Playlist& mix) {
    if (mix.urn.rfind("local:custom_mix:", 0) == 0 ||
        mix.trackingFeatureName == "personalized-tracks" ||
        mix.title.rfind("Related tracks:", 0) == 0) {
        return;
    }
    cachePlaylist(mix);
    sessionStore_.recordLocalMix(mix);
    sessionStore_.recordStatMixPlay(mix);
    cache_.invalidate("discover:auth");
    cache_.invalidate("discover:anon");
}

void SoundCloudClient::recordPlay(const core::Track& track, std::string_view contextUrn) {
    sessionStore_.recordLocalPlay(track);
    sessionStore_.recordStatPlay(track);
    if (!contextUrn.empty()) {
        if (auto cachedPl = getCachedPlaylist(0, contextUrn)) {
            if (cachedPl->trackingFeatureName != "personalized-tracks" &&
                cachedPl->title.rfind("Related tracks:", 0) != 0) {
                sessionStore_.recordLocalMix(*cachedPl);
            }
        }
        cache_.invalidate("discover:auth");
        cache_.invalidate("discover:anon");
    }
    if (track.id <= 0 || !hasAuthToken() || !ensureClientId(false)) {
        return;
    }
    const std::string url = appendClientId("/me/play-history");
    nlohmann::json body{
        {"track_urn", "soundcloud:tracks:" + std::to_string(track.id)},
    };
    if (!contextUrn.empty() && contextUrn.rfind("soundcloud:", 0) == 0) {
        body["context_urn"] = contextUrn;
    }
    auto headers = buildApiHeaders(true);
    headers["Content-Type"] = "application/json";
    (void)http_.request("POST", url, headers, core::safeJsonDump(body));
}

void SoundCloudClient::clearLocalHistory() {
    sessionStore_.clearLocalHistory();
}

void SoundCloudClient::clearPlayHistory() {
    sessionStore_.clearLocalHistory();
    cache_.invalidate("discover:auth");
    cache_.invalidate("discover:anon");
    if (hasAuthToken() && ensureClientId(false)) {
        const std::string url = appendClientId("/me/play-history");
        auto headers = buildApiHeaders(true);
        (void)http_.request("DELETE", url, headers, {});
    }
}

std::vector<int64_t> SoundCloudClient::likedTrackIdsSnapshot() const {
    std::scoped_lock lock(likesMutex_);
    return {likedTrackIds_.begin(), likedTrackIds_.end()};
}

std::vector<int64_t> SoundCloudClient::repostedTrackIdsSnapshot() const {
    std::scoped_lock lock(likesMutex_);
    return {repostedTrackIds_.begin(), repostedTrackIds_.end()};
}

std::vector<int64_t> SoundCloudClient::followedArtistIdsSnapshot() const {
    std::scoped_lock lock(likesMutex_);
    return {followedArtistIds_.begin(), followedArtistIds_.end()};
}

void SoundCloudClient::markTrackLikedLocal(int64_t trackId, bool like) {
    {
        std::scoped_lock lock(likesMutex_);
        if (like) likedTrackIds_.insert(trackId);
        else likedTrackIds_.erase(trackId);
        likedIdsLoaded_.store(true);
    }
    std::scoped_lock lock(trackCacheMutex_);
    if (auto it = trackCache_.find(trackId); it != trackCache_.end()) {
        it->second.liked = like;
    }
}

void SoundCloudClient::markArtistFollowedLocal(int64_t userId, bool followed) {
    std::scoped_lock lock(likesMutex_);
    if (followed) followedArtistIds_.insert(userId);
    else followedArtistIds_.erase(userId);
    followedIdsLoaded_.store(true);
}

void SoundCloudClient::markTrackRepostedLocal(int64_t trackId, bool reposted) {
    {
        std::scoped_lock lock(likesMutex_);
        if (reposted) repostedTrackIds_.insert(trackId);
        else repostedTrackIds_.erase(trackId);
        repostedIdsLoaded_.store(true);
    }
    std::scoped_lock lock(trackCacheMutex_);
    if (auto it = trackCache_.find(trackId); it != trackCache_.end()) {
        it->second.reposted = reposted;
    }
}

void SoundCloudClient::markTrackOfflineLocal(int64_t trackId, bool offline) {
    {
        std::scoped_lock lock(likesMutex_);
        if (offline) offlineTrackIds_.insert(trackId);
        else offlineTrackIds_.erase(trackId);
    }
    std::scoped_lock lock(trackCacheMutex_);
    if (auto it = trackCache_.find(trackId); it != trackCache_.end()) {
        it->second.offlineCached = offline;
    }
}

bool SoundCloudClient::isTrackLikedLocal(int64_t trackId) const {
    std::scoped_lock lock(likesMutex_);
    return likedTrackIds_.contains(trackId);
}

bool SoundCloudClient::isArtistFollowedLocal(int64_t userId) const {
    std::scoped_lock lock(likesMutex_);
    return followedArtistIds_.contains(userId);
}

bool SoundCloudClient::isTrackRepostedLocal(int64_t trackId) const {
    std::scoped_lock lock(likesMutex_);
    return repostedTrackIds_.contains(trackId);
}

bool SoundCloudClient::isTrackOfflineLocal(int64_t trackId) const {
    std::scoped_lock lock(likesMutex_);
    return offlineTrackIds_.contains(trackId);
}

std::string SoundCloudClient::buildApiWriteUrl(std::string_view path) {
    (void)ensureClientId(false);
    std::string ver;
    {
        std::scoped_lock lock(authMutex_);
        ver = appVersion_;
    }
    if (ver.empty()) {
        const auto page = http_.get("https://soundcloud.com/discover");
        if (page.ok()) {
            ver = extractAppVersion(page.body);
            if (!ver.empty()) {
                std::scoped_lock lock(authMutex_);
                appVersion_ = ver;
            }
        }
    }
    std::string url = appendClientId(path);
    if (!ver.empty()) {
        url += "&app_version=" + HttpClient::urlEncode(ver);
    }
    url += "&app_locale=en";
    return url;
}

std::string SoundCloudClient::buildActionUrl(std::string_view endpointPath) {
    return buildApiWriteUrl(endpointPath);
}

std::string SoundCloudClient::buildLikeUrl(int64_t meUserId, int64_t trackId) {
    return buildActionUrl("/users/" + std::to_string(meUserId) + "/track_likes/" + std::to_string(trackId));
}

std::string SoundCloudClient::buildFollowUrl(int64_t targetUserId) {
    return buildActionUrl("/me/followings/" + std::to_string(targetUserId));
}

std::string SoundCloudClient::buildRepostUrl(int64_t trackId) {
    return buildActionUrl("/me/track_reposts/" + std::to_string(trackId));
}

std::string SoundCloudClient::buildCreatePlaylistUrl() {
    return buildActionUrl("/playlists");
}

std::string SoundCloudClient::buildPlaylistUrl(int64_t playlistId) {
    return buildActionUrl("/playlists/" + std::to_string(playlistId));
}

std::string SoundCloudClient::buildPlaylistUpdateUrl(int64_t playlistId) {
    return buildActionUrl("/playlists/" + std::to_string(playlistId));
}

std::string SoundCloudClient::buildPostCommentUrl(int64_t trackId) {
    return buildActionUrl("/tracks/" + std::to_string(trackId) + "/comments");
}

std::string SoundCloudClient::buildDeleteCommentUrl(int64_t commentId) {
    return buildActionUrl("/comments/" + std::to_string(commentId));
}

void SoundCloudClient::invalidatePlaylistCache(int64_t playlistId, std::string_view urn) {
    std::scoped_lock lock(trackCacheMutex_);
    if (playlistId > 0) {
        playlistCache_.erase("i:" + std::to_string(playlistId));
    }
    if (!urn.empty()) {
        playlistCache_.erase("u:" + std::string(urn));
    }
}

bool SoundCloudClient::httpApiWrite(
    std::string_view method,
    std::string_view url,
    std::string_view jsonBody,
    std::string* outResponseBody,
    std::string* outError) {
    if (!hasAuthToken()) {
        if (outError) *outError = "Sign in required";
        return false;
    }
    if (!ensureClientId(false)) {
        if (outError) *outError = "Missing client_id";
        return false;
    }
    auto headers = buildApiHeaders(true);
    if (!jsonBody.empty()) {
        headers["Content-Type"] = "application/json";
    }
    const auto resp = http_.request(method, url, headers, jsonBody);
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return false;
    }
    if (outResponseBody) {
        *outResponseBody = resp.body;
    }
    return true;
}

void SoundCloudClient::refreshOfflineIds() {
    const auto list = sessionStore_.loadOfflineTracks();
    std::unordered_set<int64_t> ids;
    for (const auto& item : list) {
        if (item.track.id > 0) ids.insert(item.track.id);
    }
    {
        std::scoped_lock lock(likesMutex_);
        offlineTrackIds_ = std::move(ids);
    }
    std::scoped_lock cLock(trackCacheMutex_);
    for (auto& [id, tr] : trackCache_) {
        tr.offlineCached = isTrackOfflineLocal(id);
    }
}

void SoundCloudClient::refreshFollowedIds() {
    refreshFollowedArtistIds();
}

void SoundCloudClient::refreshRepostedIds() {
    refreshRepostedTrackIds();
}

UrlResolveResult SoundCloudClient::resolveUrl(std::string_view inputUrl) {
    UrlResolveResult result;
    std::string normalized(inputUrl);
    while (!normalized.empty() && std::isspace(static_cast<unsigned char>(normalized.front()))) normalized.erase(normalized.begin());
    while (!normalized.empty() && std::isspace(static_cast<unsigned char>(normalized.back()))) normalized.pop_back();
    if (normalized.empty()) {
        result.error = "Empty SoundCloud URL";
        return result;
    }
    if (normalized.rfind("http://", 0) != 0 && normalized.rfind("https://", 0) != 0) {
        normalized = "https://" + normalized;
    }
    const auto resp = apiGet("/resolve?url=" + HttpClient::urlEncode(normalized));
    if (!resp.ok()) {
        result.error = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return result;
    }
    try {
        const auto j = nlohmann::json::parse(resp.body);
        const std::string kind = j.value("kind", "");
        if (kind == "track") {
            core::Track t = core::parseTrackJson(j);
            if (t.id <= 0) {
                result.error = "Invalid track data";
                return result;
            }
            std::vector<core::Track> single{t};
            applyLikedFlags(single);
            result.kind = "track";
            result.track = single.front();
        } else if (kind == "playlist" || kind == "system-playlist") {
            core::Playlist pl = core::parsePlaylistJson(j);
            if (!pl.stubTrackIds.empty()) {
                auto hydrated = fetchPlaylistDetail(pl.id, pl.urn);
                if (hydrated) pl = std::move(*hydrated);
            } else {
                applyLikedFlags(pl);
            }
            result.kind = "playlist";
            result.playlist = std::move(pl);
        } else if (kind == "user") {
            const int64_t uid = j.value("id", int64_t{0});
            if (uid <= 0) {
                result.error = "Invalid user";
                return result;
            }
            result.kind = "user";
            result.userDetail = fetchUserDetail(uid);
        } else {
            result.error = "Unsupported SoundCloud link type: " + kind;
        }
    } catch (const std::exception& e) {
        result.error = e.what();
    }
    return result;
}

std::vector<int64_t> SoundCloudClient::fetchPlaylistTrackIds(int64_t playlistId, std::string* outError) {
    std::vector<int64_t> ids;
    const auto resp = apiGet("/playlists/" + std::to_string(playlistId));
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return ids;
    }
    try {
        const auto j = nlohmann::json::parse(resp.body);
        if (j.is_object() && j.contains("tracks") && j["tracks"].is_array()) {
            for (const auto& item : j["tracks"]) {
                if (item.is_object()) {
                    const int64_t id = item.value("id", int64_t{0});
                    if (id > 0) ids.push_back(id);
                } else if (item.is_number_integer()) {
                    const int64_t id = item.get<int64_t>();
                    if (id > 0) ids.push_back(id);
                }
            }
        }
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
    }
    return ids;
}

bool SoundCloudClient::downloadTrackToFile(
    const core::Track& track,
    const std::filesystem::path& targetPathNoExt,
    std::filesystem::path& outSavedPath,
    std::string& outFormat,
    std::string& outError) {
    core::Track full = track;
    if (full.transcodings.empty()) {
        if (auto fetched = fetchTrackDetail(full.id)) {
            full = std::move(*fetched);
        }
    }
    const auto stream = resolveStream(full, nullptr, false);
    if (!stream.error.empty() || stream.url.empty()) {
        outError = stream.error.empty() ? "Stream unavailable" : stream.error;
        return false;
    }

    std::error_code ec;
    std::filesystem::create_directories(targetPathNoExt.parent_path(), ec);

    auto writeTmpAndRename = [&outError](const std::filesystem::path& tmp, const std::filesystem::path& finalPath) {
        std::error_code rec;
        std::filesystem::remove(finalPath, rec);
        std::filesystem::rename(tmp, finalPath, rec);
        if (rec) {
            outError = "Failed to save output file";
            return false;
        }
        return true;
    };

    if (stream.protocol == "progressive") {
        outFormat = "mp3";
        outSavedPath = std::filesystem::path(targetPathNoExt.wstring() + L".mp3");
        const std::filesystem::path tmpPath(outSavedPath.wstring() + L".tmp");
        std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
        if (!ofs.is_open()) {
            outError = "Cannot create destination file";
            return false;
        }
        std::string dlErr;
        const int status = http_.streamBinary(
            stream.url,
            {},
            [&ofs](const uint8_t* ptr, size_t len, int64_t /*total*/) {
                ofs.write(reinterpret_cast<const char*>(ptr), static_cast<std::streamsize>(len));
                return ofs.good();
            },
            nullptr,
            &dlErr);
        ofs.close();
        if (status < 200 || status >= 300) {
            std::filesystem::remove(tmpPath, ec);
            outError = dlErr.empty() ? ("HTTP " + std::to_string(status)) : dlErr;
            return false;
        }
        return writeTmpAndRename(tmpPath, outSavedPath);
    }

    // HLS download (MP4 AAC -> .m4a or MP3 -> .mp3)
    const auto m3u8Resp = http_.get(stream.url);
    if (!m3u8Resp.ok()) {
        outError = m3u8Resp.error.empty() ? "Failed to download playlist" : m3u8Resp.error;
        return false;
    }
    auto pl = parseM3u8(m3u8Resp.body, stream.url);
    if (pl.isMasterPlaylist && !pl.variantUrl.empty()) {
        const auto varResp = http_.get(pl.variantUrl);
        if (varResp.ok()) pl = parseM3u8(varResp.body, pl.variantUrl);
    }
    if (pl.segments.empty()) {
        outError = "Empty HLS stream";
        return false;
    }
    const bool isMp4 = !pl.initMapUrl.empty() || stream.mimeType.find("mp4") != std::string::npos;
    outFormat = isMp4 ? "m4a" : "mp3";
    const std::wstring ext = isMp4 ? L".m4a" : L".mp3";
    outSavedPath = std::filesystem::path(targetPathNoExt.wstring() + ext);
    const std::filesystem::path tmpPath(outSavedPath.wstring() + L".tmp");

    std::ofstream ofs(tmpPath, std::ios::binary | std::ios::trunc);
    if (!ofs.is_open()) {
        outError = "Cannot create destination file";
        return false;
    }
    if (!pl.initMapUrl.empty()) {
        const auto initResp = http_.getBinary(pl.initMapUrl);
        if (!initResp.ok() || initResp.data.empty()) {
            ofs.close();
            std::filesystem::remove(tmpPath, ec);
            outError = "Failed to download HLS init map";
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(initResp.data.data()), static_cast<std::streamsize>(initResp.data.size()));
    }
    for (const auto& seg : pl.segments) {
        const auto segResp = http_.getBinary(seg.url);
        if (!segResp.ok() || segResp.data.empty()) {
            ofs.close();
            std::filesystem::remove(tmpPath, ec);
            outError = "Failed to download HLS segment";
            return false;
        }
        ofs.write(reinterpret_cast<const char*>(segResp.data.data()), static_cast<std::streamsize>(segResp.data.size()));
    }
    if (!ofs.good()) {
        ofs.close();
        std::filesystem::remove(tmpPath, ec);
        outError = "Disk write failed";
        return false;
    }
    ofs.close();
    return writeTmpAndRename(tmpPath, outSavedPath);
}

bool SoundCloudClient::sendJsonRequest(
    const std::string& method,
    const std::string& url,
    const std::string& body,
    std::string* outBody,
    std::string* outError) {
    if (!hasAuthToken()) {
        if (outError) *outError = "Sign in required";
        return false;
    }
    auto headers = buildApiHeaders(true);
    if (!body.empty()) {
        headers["Content-Type"] = "application/json";
    }
    const auto resp = http_.request(method, url, headers, body);
    if (outBody) {
        *outBody = resp.body;
    }
    if (!resp.ok()) {
        if (outError) *outError = resp.error.empty() ? ("HTTP " + std::to_string(resp.statusCode)) : resp.error;
        return false;
    }
    return true;
}

bool SoundCloudClient::setArtistFollowed(int64_t artistId, bool follow, std::string* outError) {
    if (artistId <= 0) return false;
    const std::string url = buildFollowUrl(artistId);
    if (!sendJsonRequest(follow ? "PUT" : "DELETE", url, follow ? "{}" : "", nullptr, outError)) {
        return false;
    }
    markArtistFollowedLocal(artistId, follow);
    return true;
}

bool SoundCloudClient::setTrackReposted(int64_t trackId, bool repost, std::string* outError) {
    if (trackId <= 0) return false;
    const std::string url = buildRepostUrl(trackId);
    if (!sendJsonRequest(repost ? "PUT" : "DELETE", url, repost ? "{}" : "", nullptr, outError)) {
        return false;
    }
    markTrackRepostedLocal(trackId, repost);
    return true;
}

std::optional<core::Comment> SoundCloudClient::postTrackComment(
    int64_t trackId,
    std::string_view body,
    int64_t timestampMs,
    std::string* outError) {
    nlohmann::json payload{{"comment", {{"body", std::string(body)}}}};
    if (timestampMs >= 0) {
        payload["comment"]["timestamp"] = timestampMs;
    }
    std::string respBody;
    if (!sendJsonRequest("POST", buildPostCommentUrl(trackId), core::safeJsonDump(payload), &respBody, outError)) {
        return std::nullopt;
    }
    try {
        return core::parseCommentJson(nlohmann::json::parse(respBody));
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return std::nullopt;
    }
}

bool SoundCloudClient::deleteTrackComment(int64_t commentId, std::string* outError) {
    if (commentId <= 0) return false;
    return sendJsonRequest("DELETE", buildDeleteCommentUrl(commentId), "", nullptr, outError);
}

std::optional<core::Playlist> SoundCloudClient::createPlaylist(
    std::string_view title,
    bool isPublic,
    const std::vector<int64_t>& trackIds,
    std::string* outError) {
    nlohmann::json payload{
        {"playlist", {
            {"title", std::string(title)},
            {"sharing", isPublic ? "public" : "private"},
            {"tracks", trackIds},
        }},
    };
    std::string respBody;
    if (!sendJsonRequest("POST", buildCreatePlaylistUrl(), core::safeJsonDump(payload), &respBody, outError)) {
        return std::nullopt;
    }
    try {
        auto pl = core::parsePlaylistJson(nlohmann::json::parse(respBody));
        applyLikedFlags(pl);
        cachePlaylist(pl);
        return pl;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return std::nullopt;
    }
}

std::optional<core::Playlist> SoundCloudClient::updatePlaylistTracks(
    int64_t playlistId,
    const std::vector<int64_t>& trackIds,
    std::string* outError) {
    nlohmann::json payload{{"playlist", {{"tracks", trackIds}}}};
    std::string respBody;
    if (!sendJsonRequest("PUT", buildPlaylistUrl(playlistId), core::safeJsonDump(payload), &respBody, outError)) {
        return std::nullopt;
    }
    invalidatePlaylistCache(playlistId);
    try {
        auto pl = core::parsePlaylistJson(nlohmann::json::parse(respBody));
        applyLikedFlags(pl);
        cachePlaylist(pl);
        return pl;
    } catch (const std::exception& e) {
        if (outError) *outError = e.what();
        return std::nullopt;
    }
}

bool SoundCloudClient::deletePlaylist(int64_t playlistId, std::string* outError) {
    if (playlistId <= 0) return false;
    if (!sendJsonRequest("DELETE", buildPlaylistUrl(playlistId), "", nullptr, outError)) {
        return false;
    }
    invalidatePlaylistCache(playlistId);
    return true;
}

std::optional<std::unordered_set<int64_t>> SoundCloudClient::fetchPaginatedIds(std::string_view initialEndpoint) {
    if (!hasAuthToken()) {
        return std::nullopt;
    }
    std::unordered_set<int64_t> ids;
    std::string endpoint(initialEndpoint);
    bool anyOk = false;

    for (int page = 0; page < 6 && !endpoint.empty(); ++page) {
        const auto resp = apiGet(endpoint);
        if (!resp.ok()) {
            break;
        }
        anyOk = true;
        try {
            const auto j = nlohmann::json::parse(resp.body);
            if (j.is_object() && j.contains("collection") && j["collection"].is_array()) {
                for (const auto& v : j["collection"]) {
                    if (v.is_number_integer()) {
                        ids.insert(v.get<int64_t>());
                    }
                }
            }
            if (j.is_object() && j.contains("next_href") && j["next_href"].is_string()) {
                endpoint = j["next_href"].get<std::string>();
            } else {
                endpoint.clear();
            }
        } catch (...) {
            break;
        }
    }

    if (!anyOk) {
        return std::nullopt;
    }
    return ids;
}

void SoundCloudClient::refreshLikedIds() {
    auto idsOpt = fetchPaginatedIds("/me/track_likes/ids?limit=5000");
    if (!idsOpt) {
        return;
    }
    auto ids = std::move(*idsOpt);

    // Sync cached tracks without nesting mutexes
    {
        std::scoped_lock cLock(trackCacheMutex_);
        for (auto& [id, tr] : trackCache_) {
            tr.liked = ids.contains(id);
        }
    }
    {
        std::scoped_lock lock(likesMutex_);
        likedTrackIds_ = std::move(ids);
        likedIdsLoaded_.store(true);
    }
}

void SoundCloudClient::refreshFollowedArtistIds() {
    auto idsOpt = fetchPaginatedIds("/me/followings/ids?limit=5000");
    if (!idsOpt) {
        return;
    }
    std::scoped_lock lock(likesMutex_);
    followedArtistIds_ = std::move(*idsOpt);
    followedIdsLoaded_.store(true);
}

void SoundCloudClient::refreshRepostedTrackIds() {
    auto idsOpt = fetchPaginatedIds("/me/track_reposts/ids?limit=5000");
    if (!idsOpt) {
        return;
    }
    auto ids = std::move(*idsOpt);
    {
        std::scoped_lock cLock(trackCacheMutex_);
        for (auto& [id, tr] : trackCache_) {
            tr.reposted = ids.contains(id);
        }
    }
    {
        std::scoped_lock lock(likesMutex_);
        repostedTrackIds_ = std::move(ids);
        repostedIdsLoaded_.store(true);
    }
}

bool SoundCloudClient::isTrackDisliked(int64_t trackId) const {
    const auto ids = sessionStore_.loadDislikedTrackIds();
    return std::find(ids.begin(), ids.end(), trackId) != ids.end();
}

void SoundCloudClient::setTrackDisliked(int64_t trackId, bool disliked) {
    sessionStore_.setTrackDisliked(trackId, disliked);
}

void SoundCloudClient::clearDislikedTracks() {
    sessionStore_.clearDislikedTrackIds();
}

size_t SoundCloudClient::dislikedTracksCount() const {
    return sessionStore_.loadDislikedTrackIds().size();
}

std::vector<int64_t> SoundCloudClient::dislikedTrackIdsSnapshot() const {
    return sessionStore_.loadDislikedTrackIds();
}

void SoundCloudClient::applyLikedFlags(std::vector<core::Track>& tracks) const {
    {
        std::scoped_lock lock(likesMutex_);
        const bool applyLikes = likedIdsLoaded_.load();
        const bool applyReposts = repostedIdsLoaded_.load();
        for (auto& t : tracks) {
            if (applyLikes) t.liked = likedTrackIds_.contains(t.id);
            if (applyReposts) t.reposted = repostedTrackIds_.contains(t.id);
            t.offlineCached = offlineTrackIds_.contains(t.id);
        }
    }
    const_cast<SoundCloudClient*>(this)->cacheTracks(tracks);
}

void SoundCloudClient::applyLikedFlags(core::Playlist& playlist) const {
    applyLikedFlags(playlist.tracks);
}

void SoundCloudClient::cacheTracks(const std::vector<core::Track>& tracks) {
    std::scoped_lock lock(trackCacheMutex_);
    if (trackCache_.size() > 4000) {
        trackCache_.clear();
    }
    for (const auto& t : tracks) {
        if (t.id > 0 && !t.transcodings.empty()) {
            trackCache_[t.id] = t;
        }
    }
}

std::optional<core::Track> SoundCloudClient::getCachedTrack(int64_t trackId) const {
    std::scoped_lock lock(trackCacheMutex_);
    auto it = trackCache_.find(trackId);
    if (it != trackCache_.end()) {
        return it->second;
    }
    return std::nullopt;
}

void SoundCloudClient::cachePlaylist(const core::Playlist& pl) {
    if (pl.title.empty()) {
        return;
    }
    std::scoped_lock lock(trackCacheMutex_);
    if (playlistCache_.size() > 600) {
        playlistCache_.clear();
    }
    core::Playlist summary = pl;
    summary.tracks.clear();
    summary.stubTrackIds.clear();
    if (!pl.urn.empty()) {
        playlistCache_["u:" + pl.urn] = summary;
    }
    if (pl.id > 0) {
        playlistCache_["i:" + std::to_string(pl.id)] = summary;
    }
}

void SoundCloudClient::cachePlaylists(const std::vector<core::Playlist>& playlists) {
    for (const auto& pl : playlists) {
        cachePlaylist(pl);
    }
}

std::optional<core::Playlist> SoundCloudClient::getCachedPlaylist(int64_t playlistId, std::string_view urn) const {
    std::scoped_lock lock(trackCacheMutex_);
    if (!urn.empty()) {
        if (auto it = playlistCache_.find("u:" + std::string(urn)); it != playlistCache_.end()) {
            return it->second;
        }
    }
    if (playlistId > 0) {
        if (auto it = playlistCache_.find("i:" + std::to_string(playlistId)); it != playlistCache_.end()) {
            return it->second;
        }
    }
    return std::nullopt;
}

}  // namespace our::soundcloud
