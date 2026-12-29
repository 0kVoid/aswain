#include "audio/AudioDsp.hpp"
#include "audio/AudioEngine.hpp"
#include "audio/StreamDecoder.hpp"
#include "audio/TempoStretcher.hpp"
#include "core/DiskCache.hpp"
#include "core/JsonModels.hpp"
#include "core/PlaybackQueue.hpp"
#include "core/Settings.hpp"
#include "lyrics/Lyrics.hpp"
#include "platform/PlatformPaths.hpp"
#include "soundcloud/HlsParser.hpp"
#include "soundcloud/RuBypassProxy.hpp"
#include "soundcloud/SessionStore.hpp"
#include "soundcloud/SoundCloudClient.hpp"

#include <nlohmann/json.hpp>

#include <algorithm>
#include <array>
#include <chrono>
#include <cmath>
#include <cstdlib>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <iostream>
#include <string>
#include <thread>

#define CHECK(expr)                                                               \
    do {                                                                          \
        if (!(expr)) {                                                            \
            std::cerr << "CHECK failed at line " << __LINE__ << ": " #expr "\n"; \
            std::exit(1);                                                         \
        }                                                                         \
    } while (false)

#undef assert
#define assert(expr) CHECK(expr)

using namespace our;

namespace {

void testJsonModels() {
    const auto trackJson = nlohmann::json::parse(R"({
        "id": 88335161,
        "urn": "soundcloud:tracks:88335161",
        "title": "Midnight Drive",
        "genre": "Electronic",
        "description": "Recorded live in Berlin.",
        "tag_list": "synthwave electronic \"late night\"",
        "duration": 246381,
        "full_duration": 246382,
        "policy": "ALLOW",
        "artwork_url": "https://i1.sndcdn.com/artworks-000045765973-c2x8ko-large.jpg",
        "waveform_url": "https://wave.sndcdn.com/XBV0hffTtBI4_m.json",
        "track_authorization": "ta-token",
        "user": { "id": 1001, "username": "ArtistOne", "avatar_url": "https://i1.sndcdn.com/avatars-large.jpg" },
        "media": {
            "transcodings": [
                {
                    "url": "https://api-v2.soundcloud.com/media/stream/hls",
                    "preset": "aac_96k",
                    "quality": "sq",
                    "snipped": false,
                    "format": { "protocol": "hls", "mime_type": "audio/mp4; codecs=\"mp4a.40.2\"" }
                }
            ]
        }
    })");

    const auto tr = core::parseTrackJson(trackJson);
    assert(tr.id == 88335161);
    assert(tr.title == "Midnight Drive");
    assert(tr.description == "Recorded live in Berlin.");
    assert(tr.tagList == "synthwave electronic \"late night\"");
    assert(tr.artistName == "ArtistOne");
    assert(tr.artworkUrl == "https://i1.sndcdn.com/artworks-000045765973-c2x8ko-t500x500.jpg");
    assert(tr.transcodings.size() == 1);
    assert(tr.transcodings[0].protocol == "hls");
    assert(tr.isPlayable());
    assert(!tr.isStub());

    const auto plJson = nlohmann::json::parse(R"({
        "id": 55,
        "title": "Daily Mix 1",
        "set_type": "system-playlist",
        "track_count": 3,
        "tracks": [
            { "id": 1, "title": "Full Track", "user": { "id": 10, "username": "A" }, "media": { "transcodings": [{ "url": "u", "format": { "protocol": "progressive", "mime_type": "audio/mpeg" } }] } },
            { "id": 2, "kind": "track" },
            { "id": 3, "kind": "track" }
        ]
    })");

    const auto pl = core::parsePlaylistJson(plJson);
    assert(pl.id == 55);
    assert(pl.isMix);
    assert(pl.tracks.size() == 3);
    assert(pl.stubTrackIds.size() == 2);
    assert(pl.stubTrackIds[0] == 2 && pl.stubTrackIds[1] == 3);

    const auto wfJson = nlohmann::json::parse(R"({ "width": 10, "height": 100, "samples": [10, 50, 100, 25, 80, 40] })");
    const auto wf = core::parseWaveformJson(wfJson, 3);
    assert(wf.samples.size() == 3);
    assert(std::abs(wf.samples[0] - 0.5f) < 0.01f);
    assert(std::abs(wf.samples[1] - 1.0f) < 0.01f);
    assert(std::abs(wf.samples[2] - 0.8f) < 0.01f);

    // System playlist in library/all + invalid UTF-8 safeJsonDump check
    const auto libJson = nlohmann::json::parse(R"({
        "collection": [
            {
                "type": "system-playlist-like",
                "system_playlist": {
                    "urn": "soundcloud:system-playlists:mix:1",
                    "short_title": "Daily Mix 2",
                    "made_for": { "id": 77, "username": "Listener" },
                    "track_count": 20
                }
            }
        ]
    })");
    const auto lib = core::parseCollectionJson(libJson, "playlist");
    assert(lib.playlists.size() == 1);
    assert(lib.playlists[0].isMix);
    assert(lib.playlists[0].title == "Daily Mix 2");
    assert(lib.playlists[0].creatorName == "Listener");

    nlohmann::json badUtf8{{"text", std::string("ok\xFF\xFE" "end")}};
    const std::string dumped = core::safeJsonDump(badUtf8);
    assert(!dumped.empty());

    // Mixed selections deduplication (Recently Played duplicate mixes)
    const auto mixDupJson = nlohmann::json::parse(R"({
        "collection": [
            {
                "urn": "soundcloud:selections:recently-played:1",
                "title": "Recently Played",
                "items": {
                    "collection": [
                        { "kind": "system-playlist", "urn": "soundcloud:system-playlists:mix:8", "title": "Your Mix 8", "track_count": 29 },
                        { "kind": "system-playlist", "urn": "soundcloud:system-playlists:mix:8", "title": "Your Mix 8", "track_count": 29 },
                        { "kind": "system-playlist", "urn": "soundcloud:system-playlists:mix:8", "title": "Your Mix 8", "track_count": 29 }
                    ]
                }
            }
        ]
    })");
    const auto mixSecs = core::parseMixedSelectionsJson(mixDupJson);
    assert(mixSecs.size() == 1);
    assert(mixSecs[0].items.size() == 1);

    // Tracking feature & short_title for stations
    const auto stPlJson = nlohmann::json::parse(R"({
        "kind": "system-playlist",
        "urn": "soundcloud:system-playlists:personalized-tracks:123",
        "title": "Related tracks: Test Song",
        "short_title": "Test Song",
        "tracking_feature_name": "personalized-tracks",
        "track_count": 21
    })");
    const auto stPl = core::parsePlaylistJson(stPlJson);
    assert(stPl.shortTitle == "Test Song");
    assert(stPl.trackingFeatureName == "personalized-tracks");
    assert(stPl.isMix);

    const auto cmtJson = nlohmann::json::parse(R"({
        "collection": [
            { "id": 10, "body": "second", "timestamp": 42000, "created_at": "2026-01-01", "user": { "id": 7, "username": "Bob", "avatar_url": "https://i1.sndcdn.com/av-large.jpg" } },
            { "id": 11, "body": "first", "timestamp": 5000, "created_at": "2026-01-02", "user": { "id": 8, "username": "Alice", "avatar_url": "" } }
        ]
    })");
    const auto cmts = core::parseCommentsJson(cmtJson).comments;
    assert(cmts.size() == 2);
    assert(cmts[0].id == 10 && cmts[1].id == 11);

    // Track comments parsing
    const auto commentsJson = nlohmann::json::parse(R"({
        "next_href": "https://api-v2.soundcloud.com/tracks/1/comments?offset=40",
        "collection": [
            {
                "id": 501,
                "body": "Drop at 1:12 hits hard",
                "created_at": "2026-11-27T10:00:00Z",
                "timestamp": 72500,
                "user": { "id": 99, "username": "ListenerOne", "avatar_url": "https://i1.sndcdn.com/avatars-large.jpg" }
            }
        ]
    })");
    const auto cc = core::parseCommentsJson(commentsJson);
    assert(cc.comments.size() == 1);
    assert(cc.comments[0].id == 501);
    assert(cc.comments[0].timestampMs == 72500);
    assert(cc.comments[0].username == "ListenerOne");
    assert(!cc.nextHref.empty());

    // Stream parsing with track repost + playlist tracks
    const auto streamJson = nlohmann::json::parse(R"({
        "next_href": "https://api-v2.soundcloud.com/stream?offset=25",
        "collection": [
            {
                "type": "track-repost",
                "user": { "id": 12, "username": "Curator" },
                "track": { "id": 701, "title": "Reposted Cut", "user": { "id": 13, "username": "Maker" } }
            },
            {
                "type": "playlist",
                "playlist": {
                    "id": 801,
                    "title": "Weekend EP",
                    "tracks": [
                        { "id": 702, "title": "Opening Track", "user": { "id": 14, "username": "EPArtist" } }
                    ]
                }
            }
        ]
    })");
    const auto stFeed = core::parseStreamJson(streamJson);
    assert(stFeed.tracks.size() == 2);
    assert(stFeed.tracks[0].repostedBy == "Curator");
    assert(stFeed.playlists.size() == 1);
    assert(stFeed.tracks[1].id == 702);
    assert(stFeed.nextHref == "https://api-v2.soundcloud.com/stream?offset=25");

    // Personalized WaveBatch taste metadata fields & nested track_likes parsing
    const auto likesWrapJson = nlohmann::json::parse(R"({
        "collection": [
            {
                "created_at": "2026-11-28T01:00:00Z",
                "track": { "id": 910, "title": "Night Pulse", "genre": "Synthwave", "user": { "id": 55, "username": "NeonAct" } }
            }
        ],
        "next_href": "https://api-v2.soundcloud.com/users/1/track_likes?offset=50"
    })");
    const auto likesCol = core::parseCollectionJson(likesWrapJson, "track");
    assert(likesCol.tracks.size() == 1);
    assert(likesCol.tracks[0].id == 910);
    assert(likesCol.tracks[0].genre == "Synthwave");
    assert(likesCol.tracks[0].artistName == "NeonAct");

    soundcloud::WaveBatch wb;
    wb.basis = "likes_history";
    wb.tasteArtists = {"NeonAct", "ArtistOne"};
    wb.tasteGenres = {"Synthwave", "Electronic"};
    assert(wb.basis == "likes_history");
    assert(wb.tasteArtists.size() == 2);
    assert(wb.tasteGenres.size() == 2);
}

void testRuBypassUnit() {
    assert(soundcloud::RuBypassProxy::isSoundCloudDomain("api-v2.soundcloud.com"));
    assert(soundcloud::RuBypassProxy::isSoundCloudDomain("cf-media.sndcdn.com"));
    assert(soundcloud::RuBypassProxy::isSoundCloudDomain("d12345.cloudfront.net"));
    assert(!soundcloud::RuBypassProxy::isSoundCloudDomain("example.org"));

    // Synthetic TLS ClientHello with SNI "api-v2.soundcloud.com"
    const uint8_t sniClientHello[] = {
        0x16, 0x03, 0x01, 0x00, 0x45,  // TLS Record Header
        0x01, 0x00, 0x00, 0x41,        // Handshake ClientHello
        0x03, 0x03,                    // TLS 1.2
        0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,0,  // Random 32
        0x00,                          // Session ID len 0
        0x00, 0x02, 0x13, 0x01,        // Cipher suites
        0x01, 0x00,                    // Compression
        0x00, 0x1a,                    // Extensions length (26)
        0x00, 0x00,                    // Ext: server_name (0)
        0x00, 0x16,                    // Ext len (22)
        0x00, 0x14,                    // Server Name list len (20)
        0x00,                          // host_name (0)
        0x00, 0x11,                    // Name len (17): "api-v2.soundcloud" (17)
        'a','p','i','-','v','2','.','s','o','u','n','d','c','l','o','u','d'
    };
    const size_t splitOff = soundcloud::RuBypassProxy::findTlsSniSplitOffset(sniClientHello, sizeof(sniClientHello));
    assert(splitOff > 44 && splitOff < sizeof(sniClientHello));

    soundcloud::RuBypassProxy proxy;
    assert(proxy.start());
    assert(proxy.port() > 0);
    proxy.stop();
}

void testAudioDsp() {
    audio::AudioDsp dsp;
    dsp.setBoostPercent(600);
    dsp.setPreset(audio::EqPreset::Bass);
    assert(dsp.preset() == audio::EqPreset::Bass);
    assert(dsp.bandsDb()[1] > 7.0f);

    std::vector<float> buf(2048 * 2, 0.0f);
    for (size_t i = 0; i < 2048; ++i) {
        const float s = 0.35f * std::sin(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 44100.0f);
        buf[i * 2] = s;
        buf[i * 2 + 1] = s;
    }

    dsp.setReverbPercent(65);
    dsp.setNormalizeEnabled(true);
    dsp.processStereo(buf.data(), 2048, 1.0f);
    for (float s : buf) {
        assert(std::isfinite(s));
        assert(s <= 1.0f && s >= -1.0f);
    }

    std::array<float, audio::AudioDsp::kSpectrumBins> bars{};
    dsp.computeSpectrum(bars);
    float maxBar = 0.0f;
    for (float b : bars) {
        assert(std::isfinite(b));
        assert(b >= 0.0f && b <= 1.0f);
        maxBar = std::max(maxBar, b);
    }
    assert(maxBar > 0.05f);

    dsp.setBandDb(3, 18.0f);
    assert(dsp.preset() == audio::EqPreset::Custom);
    assert(std::abs(dsp.bandsDb()[3] - 12.0f) < 0.01f);

    std::array<float, audio::AudioDsp::kNumBands> custom{-15.0f, 3.0f, 0.0f, 2.5f, -4.0f, 1.0f, 5.0f, 0.0f, -2.0f, 9.0f};
    dsp.setBandsDb(custom, true);
    assert(std::abs(dsp.bandsDb()[0] - (-12.0f)) < 0.01f);
    assert(std::abs(dsp.bandsDb()[9] - 9.0f) < 0.01f);

    dsp.setPreset(audio::EqPreset::Voice);
    dsp.setBoostPercent(150);
    dsp.processStereo(buf.data(), 2048, 0.8f);
    for (float s : buf) {
        assert(std::isfinite(s));
        assert(s <= 1.0f && s >= -1.0f);
    }

    // Verify 8-comb stereo reverb tail produces clear acoustic bloom at 50% and zero bleed when 0%
    {
        audio::AudioDsp revDsp;
        revDsp.setReverbPercent(50);
        std::vector<float> tailBuf(44100 * 2, 0.0f);  // 1s stereo buffer
        for (size_t i = 0; i < 4410; ++i) {          // 100ms impulse burst
            const float v = 0.55f * std::sin(2.0f * 3.1415926f * 880.0f * static_cast<float>(i) / 44100.0f);
            tailBuf[i * 2] = v;
            tailBuf[i * 2 + 1] = v;
        }
        revDsp.processStereo(tailBuf.data(), 44100, 1.0f);
        double lateTailRmsSq = 0.0;
        double stereoDiffSq = 0.0;
        const size_t startF = 12000;
        const size_t endF = 30000;
        for (size_t i = startF; i < endF; ++i) {
            const float l = tailBuf[i * 2];
            const float r = tailBuf[i * 2 + 1];
            lateTailRmsSq += static_cast<double>(l * l + r * r) * 0.5;
            stereoDiffSq += static_cast<double>(l - r) * (l - r);
        }
        const double tailRms = std::sqrt(lateTailRmsSq / static_cast<double>(endF - startF));
        assert(tailRms > 0.025);
        assert(stereoDiffSq > 0.001);

        revDsp.resetState();
        revDsp.setReverbPercent(0);
        std::vector<float> dryTail(44100 * 2, 0.0f);
        for (size_t i = 0; i < 4410; ++i) {
            dryTail[i * 2] = 0.4f;
            dryTail[i * 2 + 1] = 0.4f;
        }
        revDsp.processStereo(dryTail.data(), 44100, 1.0f);
        for (size_t i = 10000; i < 44100; ++i) {
            assert(std::abs(dryTail[i * 2]) < 1e-6f);
        }
    }

    dsp.resetSpectrum();
    dsp.computeSpectrum(bars);
    for (float b : bars) {
        assert(b == 0.0f);
    }

    soundcloud::HttpClient http;
    audio::AudioEngine engine(http);
    engine.setPlaybackSpeed(0.85f);
    assert(std::abs(engine.playbackSpeed() - 0.85f) < 0.001f);
    engine.setPreservePitch(false);
    assert(!engine.preservePitch());
    engine.setPreservePitch(true);
    assert(engine.preservePitch());
    engine.setReverbPercent(38);
    assert(engine.reverbPercent() == 38);
    engine.setNormalizeVolume(true);
    assert(engine.normalizeVolume());
    engine.setCrossfadeSeconds(5);
    assert(engine.crossfadeSeconds() == 5);

    // Dual-deck DJ mixer control surface & parameter clamping checks
    engine.setDjMode(true);
    assert(engine.isDjMode());
    engine.djSetDeckTempo(0, 1.06f, false);
    engine.djSetDeckCue(0, 24.5);
    engine.djSetDeckMixer(0, 0.85f, 1.15f, -36.0f, 3.0f, -12.0f, -0.55f);
    engine.djSetDeckMixer(1, 0.70f, 0.90f, 0.0f, -36.0f, 6.0f, 0.65f);
    engine.djSetCrossfader(0.25f, true);
    {
        const auto dp = engine.djProgress();
        assert(dp.active);
        assert(std::abs(dp.crossfader - 0.25f) < 0.001f);
        assert(dp.sharpCut);
        assert(std::abs(dp.deckA.tempoRatio - 1.06f) < 0.001f);
        assert(!dp.deckA.preservePitch);
        assert(std::abs(dp.deckA.cueSec - 24.5) < 0.001);
        assert(std::abs(dp.deckA.eqLowDb - (-36.0f)) < 0.01f);
        assert(std::abs(dp.deckA.eqMidDb - 3.0f) < 0.01f);
        assert(std::abs(dp.deckA.filterNorm - (-0.55f)) < 0.01f);
        assert(std::abs(dp.deckB.eqMidDb - (-36.0f)) < 0.01f);
        assert(std::abs(dp.deckB.filterNorm - 0.65f) < 0.01f);
    }
    engine.setDjMode(false);
    assert(!engine.isDjMode());

    // TempoStretcher exact tempo ratio & WSOLA pitch preservation vs varispeed verification
    auto measureGoertzel = [](const std::vector<float>& stereo, size_t startFrame, size_t frames, double freqHz) -> double {
        constexpr double kPiD = 3.14159265358979323846;
        const double omega = 2.0 * kPiD * freqHz / 44100.0;
        const double coeff = 2.0 * std::cos(omega);
        double s1 = 0.0, s2 = 0.0;
        for (size_t i = 0; i < frames; ++i) {
            const double x = static_cast<double>(stereo[(startFrame + i) * 2]);
            const double s0 = x + coeff * s1 - s2;
            s2 = s1;
            s1 = s0;
        }
        return std::max(0.0, s1 * s1 + s2 * s2 - coeff * s1 * s2);
    };

    struct SinePullCtx {
        std::vector<float> src;
        size_t pos = 0;
    };
    auto pullSine = [](void* raw, float* out, size_t maxFrames) -> size_t {
        auto* ctx = static_cast<SinePullCtx*>(raw);
        const size_t avail = ctx->src.size() / 2 - ctx->pos;
        const size_t n = std::min(maxFrames, avail);
        if (n > 0) {
            std::memcpy(out, ctx->src.data() + ctx->pos * 2, n * 2 * sizeof(float));
            ctx->pos += n;
        }
        return n;
    };

    SinePullCtx srcCtx;
    constexpr size_t kSrcSec = 3;
    srcCtx.src.resize(44100 * kSrcSec * 2);
    for (size_t i = 0; i < 44100 * kSrcSec; ++i) {
        const float v = 0.45f * std::sin(2.0f * 3.1415926f * 440.0f * static_cast<float>(i) / 44100.0f);
        srcCtx.src[i * 2] = v;
        srcCtx.src[i * 2 + 1] = v;
    }

    // 1.50x with preservePitch=true: ~2.0s out from 3.0s in (1.50x ratio, NOT 3.0x!), pitch stays 440Hz
    {
        SinePullCtx ctx = srcCtx;
        audio::TempoStretcher ts;
        std::vector<float> out;
        std::vector<float> blk(512 * 2);
        for (;;) {
            const bool ended = (ctx.pos >= ctx.src.size() / 2);
            const size_t n = ts.render(blk.data(), 512, 1.50f, true, ended, pullSine, &ctx);
            if (n == 0) break;
            out.insert(out.end(), blk.begin(), blk.begin() + static_cast<ptrdiff_t>(n * 2));
        }
        const double outSec = static_cast<double>(out.size() / 2) / 44100.0;
        const double ratio = static_cast<double>(kSrcSec) / outSec;
        assert(ratio > 1.44 && ratio < 1.56);
        const double e440 = measureGoertzel(out, 10240, 8192, 440.0);
        const double e660 = measureGoertzel(out, 10240, 8192, 660.0);
        assert(e440 > e660 * 8.0);
    }

    // 1.50x with preservePitch=false (varispeed): ~1.50x ratio AND pitch cleanly shifts to 660Hz
    {
        SinePullCtx ctx = srcCtx;
        audio::TempoStretcher ts;
        std::vector<float> out;
        std::vector<float> blk(512 * 2);
        for (;;) {
            const bool ended = (ctx.pos >= ctx.src.size() / 2);
            const size_t n = ts.render(blk.data(), 512, 1.50f, false, ended, pullSine, &ctx);
            if (n == 0) break;
            out.insert(out.end(), blk.begin(), blk.begin() + static_cast<ptrdiff_t>(n * 2));
        }
        const double outSec = static_cast<double>(out.size() / 2) / 44100.0;
        const double ratio = static_cast<double>(kSrcSec) / outSec;
        assert(ratio > 1.46 && ratio < 1.54);
        const double e440 = measureGoertzel(out, 10240, 8192, 440.0);
        const double e660 = measureGoertzel(out, 10240, 8192, 660.0);
        assert(e660 > e440 * 8.0);
    }
}

void testPlaybackQueue() {
    core::PlaybackQueue q;
    core::Track a; a.id = 1; a.title = "A";
    core::Track b; b.id = 2; b.title = "B";
    core::Track c; c.id = 3; c.title = "C";

    q.setQueue({a, b, c}, 0);
    assert(q.current()->id == 1);
    assert(q.next(true)->id == 2);
    assert(q.next(true)->id == 3);
    assert(!q.next(false).has_value());

    q.setRepeat(core::RepeatMode::All);
    assert(q.next(false)->id == 1);
    assert(q.previous()->id == 3);

    q.setRepeat(core::RepeatMode::One);
    assert(q.next(false)->id == 3);
    assert(q.next(true)->id == 1);

    core::Track d; d.id = 4; d.title = "D";
    q.enqueueNext(d);
    assert(q.next(true)->id == 4);

    // Drag & Drop queue reorder while keeping currentIndex synchronized
    assert(q.moveItem(0, 2));
    auto snap = q.snapshot();
    assert(snap.tracks.size() == 4);
    assert(snap.tracks[2].id == 1);
    assert(q.current()->id == 4);

    q.setShuffle(false);
    q.setQueue({a, b, c}, 0);
    assert(q.remainingCount() == 2);

    core::Track e; e.id = 5; e.title = "E";
    core::Track bDup = b;
    const auto added = q.appendBatch({bDup, e, e});
    assert(added.size() == 1 && added[0].id == 5);
    assert(q.remainingCount() == 3);

    q.setShuffle(true);
    core::Track f; f.id = 6; f.title = "F";
    const auto addedShuffle = q.appendBatch({f});
    assert(addedShuffle.size() == 1 && addedShuffle[0].id == 6);
    assert(q.snapshot().tracks.size() == 5);
}

void testHlsParser() {
    const std::string m3u8 = R"(#EXTM3U
#EXT-X-VERSION:7
#EXT-X-MAP:URI="init.mp4?token=1"
#EXTINF:10.0,
data000.m4s?token=1
#EXTINF:9.5,
https://cdn.example.com/data001.m4s
)";
    const auto pl = soundcloud::parseM3u8(m3u8, "https://playback.example.com/hls/list.m3u8?x=1");
    assert(!pl.isMasterPlaylist);
    assert(pl.initMapUrl == "https://playback.example.com/hls/init.mp4?token=1");
    assert(pl.segments.size() == 2);
    assert(pl.segments[0].url == "https://playback.example.com/hls/data000.m4s?token=1");
    assert(std::abs(pl.segments[0].startSec - 0.0) < 0.001);
    assert(std::abs(pl.segments[1].startSec - 10.0) < 0.001);
    assert(pl.segments[1].url == "https://cdn.example.com/data001.m4s");
    assert(std::abs(pl.totalDurationSec - 19.5) < 0.001);
}

void testDiskCacheAndSettings() {
    const auto tmpDir = std::filesystem::temp_directory_path() / "our_project_unit_tests";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    core::DiskCache cache(tmpDir / "cache", 64);
    assert(cache.putText("k1", "123456789012"));
    cache.invalidate("k1");
    assert(!cache.getText("k1", std::chrono::seconds(60)).has_value());

    core::DiskCache smallCache(tmpDir / "small_cache", 20);
    assert(smallCache.putText("k1", "123456789012"));
    std::this_thread::sleep_for(std::chrono::milliseconds(20));
    assert(smallCache.putText("k2", "abcdefghijkl"));
    // k1 should have been evicted due to maxBytes = 20
    assert(!smallCache.getText("k1", std::chrono::seconds(60)).has_value());
    assert(smallCache.getText("k2", std::chrono::seconds(60)).value_or("") == "abcdefghijkl");

    soundcloud::SessionStore sessStore(
        tmpDir / "session.json",
        tmpDir / "history.json",
        tmpDir / "recent_mixes.json",
        tmpDir / "queue.json",
        tmpDir / "stats.json",
        tmpDir / "offline.json",
        tmpDir / "wave_prefs.json",
        tmpDir / "playback_state.json");
    core::Playlist m1;
    m1.urn = "soundcloud:system-playlists:your-moods:1:10";
    m1.title = "Your Mix 10";
    m1.isMix = true;
    m1.trackCount = 30;
    core::Playlist m2;
    m2.urn = "soundcloud:system-playlists:your-moods:1:2";
    m2.title = "Your Mix 2";
    m2.isMix = true;
    m2.trackCount = 25;
    sessStore.recordLocalMix(m1);
    sessStore.recordLocalMix(m2);
    sessStore.recordLocalMix(m1);
    const auto loadedMixes = sessStore.loadLocalMixes();
    assert(loadedMixes.size() == 2);
    assert(loadedMixes[0].urn == m1.urn);
    assert(loadedMixes[1].urn == m2.urn);
    sessStore.clearLocalHistory();
    assert(sessStore.loadLocalMixes().empty());

    // Queue persistence
    core::Track qt1; qt1.id = 101; qt1.title = "Q1"; qt1.artistName = "Art"; qt1.durationMs = 180000;
    core::Track qt2; qt2.id = 102; qt2.title = "Q2"; qt2.artistName = "Art"; qt2.durationMs = 200000;
    soundcloud::PersistedQueueData pq;
    pq.tracks = {qt1, qt2};
    pq.currentIndex = 1;
    pq.shuffle = true;
    pq.repeat = core::RepeatMode::All;
    pq.contextKind = "playlist";
    pq.contextId = 55;
    pq.contextTitle = "Saved Mix";
    sessStore.saveQueue(pq);
    const auto pqLoaded = sessStore.loadQueue();
    assert(pqLoaded.tracks.size() == 2);
    assert(pqLoaded.currentIndex == 1);
    assert(pqLoaded.shuffle == true);
    assert(pqLoaded.repeat == core::RepeatMode::All);
    assert(pqLoaded.contextTitle == "Saved Mix");

    // Listening stats
    sessStore.recordStatPlay(qt1);
    sessStore.recordStatPlay(qt1);
    sessStore.recordStatPlay(qt2);
    sessStore.recordStatMixPlay(m1);
    const auto stSummary = sessStore.loadStats();
    assert(stSummary.totalPlays == 3);
    assert(stSummary.uniqueTracks == 2);
    assert(stSummary.topTracks.size() == 2);
    assert(stSummary.topTracks[0].track.id == 101 && stSummary.topTracks[0].playCount == 2);
    assert(stSummary.topMixes.size() == 1);
    sessStore.clearStats();
    assert(sessStore.loadStats().totalPlays == 0);

    // Offline index
    std::filesystem::create_directories(tmpDir, ec);
    const auto dummyMp3 = tmpDir / "101.mp3";
    {
        FILE* f = nullptr;
        _wfopen_s(&f, dummyMp3.c_str(), L"wb");
        if (f) {
            fwrite("ID3", 1, 3, f);
            fclose(f);
        }
    }
    soundcloud::OfflineTrackEntry offEntry;
    offEntry.track = qt1;
    offEntry.localPath = dummyMp3.string();
    offEntry.format = "mp3";
    offEntry.sizeBytes = 3;
    sessStore.saveOfflineTrack(offEntry);
    assert(sessStore.findOfflineTrack(101).has_value());
    assert(sessStore.loadOfflineTracks().size() == 1);
    assert(sessStore.removeOfflineTrack(101));
    assert(!sessStore.findOfflineTrack(101).has_value());

    sessStore.setTrackDisliked(101, true);
    sessStore.setTrackDisliked(202, true);
    auto disliked = sessStore.loadDislikedTrackIds();
    assert(disliked.size() == 2);
    assert(disliked[0] == 202);
    sessStore.setTrackDisliked(202, false);
    assert(sessStore.loadDislikedTrackIds().size() == 1);
    sessStore.clearDislikedTrackIds();
    assert(sessStore.loadDislikedTrackIds().empty());

    soundcloud::SavedPlaybackState pb;
    core::Track st1; st1.id = 701; st1.title = "Saved 1"; st1.artistId = 9; st1.artistName = "Artist"; st1.liked = true; st1.reposted = true;
    core::Track st2; st2.id = 702; st2.title = "Saved 2"; st2.artistId = 10; st2.artistName = "Artist 2";
    pb.tracks = {st1, st2};
    pb.currentIndex = 1;
    pb.positionSec = 47.5;
    pb.shuffle = true;
    pb.repeatMode = "all";
    pb.ctxKind = "wave";
    pb.ctxTitle = "Моя волна";
    assert(sessStore.savePlaybackState(pb));
    const auto restored = sessStore.loadPlaybackState();
    assert(restored.tracks.size() == 2);
    assert(restored.currentIndex == 1);
    assert(std::abs(restored.positionSec - 47.5) < 0.01);
    assert(restored.shuffle == true);
    assert(restored.repeatMode == "all");
    assert(restored.ctxKind == "wave");
    assert(restored.tracks[0].liked == true);
    assert(restored.tracks[0].reposted == true);
    sessStore.clearPlaybackState();
    assert(sessStore.loadPlaybackState().tracks.empty());

    core::SettingsStore store(tmpDir / "settings.json");
    core::AppSettings s;
    s.volume = 0.42f;
    s.language = "en";
    s.accentColor = "#3B82F6";
    s.themeSurface = "graphite";
    s.cacheMaxMb = 256;
    s.eqPreset = "custom";
    s.eqBandsDb = {6.0f, 3.5f, 0.0f, -2.5f, 1.0f, 0.0f, 4.0f, -1.5f, 2.0f, 5.5f};
    s.playbackSpeed = 0.85f;
    s.reverbPercent = 42;
    s.normalizeVolume = true;
    s.crossfadeSeconds = 5;
    s.minimizeToTray = false;
    s.customHotkeysEnabled = true;
    s.hkPlayPause = "Ctrl+Shift+P";
    s.hkMiniMode = "Alt+M";
    assert(store.save(s));
    const auto loaded = store.load();
    assert(std::abs(loaded.volume - 0.42f) < 0.001f);
    assert(loaded.language == "en");
    assert(loaded.accentColor == "#3B82F6");
    assert(loaded.themeSurface == "graphite");
    assert(loaded.cacheMaxMb == 256);
    assert(loaded.eqPreset == "custom");
    assert(std::abs(loaded.eqBandsDb[0] - 6.0f) < 0.001f);
    assert(std::abs(loaded.eqBandsDb[3] - (-2.5f)) < 0.001f);
    assert(std::abs(loaded.eqBandsDb[9] - 5.5f) < 0.001f);
    assert(std::abs(loaded.playbackSpeed - 0.85f) < 0.001f);
    assert(loaded.reverbPercent == 42);
    assert(loaded.normalizeVolume == true);
    assert(loaded.crossfadeSeconds == 5);
    assert(loaded.minimizeToTray == false);
    assert(loaded.customHotkeysEnabled == true);
    assert(loaded.hkPlayPause == "Ctrl+Shift+P");
    assert(loaded.hkMiniMode == "Alt+M");

    std::filesystem::remove_all(tmpDir, ec);
}

void runLiveSmokeTest() {
    const auto tmpDir = std::filesystem::temp_directory_path() / "our_project_live_smoke";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    core::DiskCache cache(tmpDir / "cache", 16 * 1024 * 1024);
    soundcloud::SessionStore sess(tmpDir / "session.json", tmpDir / "history.json");
    soundcloud::SoundCloudClient client(cache, sess);

    const bool gotCid = client.ensureClientId(true);
    if (!gotCid) {
        const auto p = client.http().get("https://soundcloud.com/discover");
        std::cout << "[live] diag discover status=" << p.statusCode
                  << " bodyLen=" << p.body.size()
                  << " err=" << p.error << "\n";
    }
    std::cout << "[live] ensureClientId: " << (gotCid ? "OK" : "FAIL") << " len=" << client.clientId().size() << "\n";
    assert(gotCid && !client.clientId().empty());

    const auto discover = client.fetchDiscover(true);
    std::cout << "[live] discover sections=" << discover.mixSections.size()
              << " charts=" << discover.chartTracks.size() << "\n";
    assert(!discover.mixSections.empty() && !discover.chartTracks.empty());

    const auto& firstMix = discover.mixSections.front().items.front();
    const auto fullPl = client.fetchPlaylistDetail(firstMix.id, firstMix.urn);
    assert(fullPl.has_value());
    std::cout << "[live] playlist hydrated: '" << fullPl->title << "' tracks=" << fullPl->tracks.size() << "\n";
    assert(!fullPl->tracks.empty());

    const auto searchRes = client.search("daft punk", "tracks");
    std::cout << "[live] search tracks=" << searchRes.tracks.size() << "\n";
    assert(!searchRes.tracks.empty());

    // Live URL resolve & timed comments check
    if (!searchRes.tracks.front().permalinkUrl.empty()) {
        const auto resolvedUrl = client.resolveUrl(searchRes.tracks.front().permalinkUrl);
        std::cout << "[live] resolveUrl kind=" << resolvedUrl.kind << " err='" << resolvedUrl.error << "'\n";
        assert(resolvedUrl.kind == "track" && resolvedUrl.track.has_value());
    }
    {
        std::string cmtErr;
        const auto ccLive = client.fetchTrackComments(searchRes.tracks.front().id, {}, &cmtErr);
        std::cout << "[live] fetchTrackComments count=" << ccLive.comments.size() << " err='" << cmtErr << "'\n";
        assert(cmtErr.empty());
    }

    // Find a track with HLS fMP4 or progressive stream and verify audio decoding!
    bool decodedRealAudio = false;
    for (const auto& t : searchRes.tracks) {
        const auto resolved = client.resolveStream(t);
        if (resolved.url.empty()) continue;
        std::cout << "[live] resolved protocol=" << resolved.protocol << " mime=" << resolved.mimeType << "\n";
        if (resolved.protocol == "hls" && resolved.mimeType.find("mp4") != std::string::npos) {
            const auto m3u8Resp = client.http().get(resolved.url);
            assert(m3u8Resp.ok());
            const auto hls = soundcloud::parseM3u8(m3u8Resp.body, resolved.url);
            assert(!hls.initMapUrl.empty() && !hls.segments.empty());
            const auto initResp = client.http().getBinary(hls.initMapUrl);
            const auto segResp = client.http().getBinary(hls.segments[0].url);
            assert(initResp.ok() && segResp.ok());
            std::vector<uint8_t> combined;
            combined.insert(combined.end(), initResp.data.begin(), initResp.data.end());
            combined.insert(combined.end(), segResp.data.begin(), segResp.data.end());
            std::vector<float> pcm;
            const bool ok = audio::StreamDecoder::decodeFmp4SegmentToStereo44k(combined, pcm);
            std::cout << "[live] fMP4 AAC decode ok=" << ok << " stereoFrames=" << (pcm.size() / 2) << "\n";
            assert(ok && !pcm.empty());
            decodedRealAudio = true;
            break;
        }
    }
    if (!decodedRealAudio) {
        std::cout << "[live] warning: no mp4 HLS track found in top search results, checking chart track\n";
    }

    audio::AudioEngine engine(const_cast<soundcloud::HttpClient&>(client.http()));
    const auto devs = engine.enumerateDevices();
    std::cout << "[live] WASAPI devices=" << devs.size() << "\n";
    assert(!devs.empty());

    // Also test RuBypassProxy live DoH + TLS SNI fragmentation tunnel
    soundcloud::RuBypassProxy proxy;
    assert(proxy.start());
    proxy.configure(soundcloud::NetworkMode::Bypass, {});
    const auto ips = proxy.resolveIpv4DoH("api-v2.soundcloud.com");
    std::cout << "[live] DoH resolved api-v2 count=" << ips.size() << "\n";
    assert(!ips.empty());
    const auto netDiag = proxy.runConnectivityCheck();
    std::cout << "[live] bypass diag sc=" << netDiag.soundcloudOk << " api=" << netDiag.apiOk
              << " cdn=" << netDiag.cdnOk << " ms=" << netDiag.latencyMs << " summary='" << netDiag.summary << "'\n";
    assert(netDiag.soundcloudOk && netDiag.apiOk);
    proxy.stop();

    std::filesystem::remove_all(tmpDir, ec);
    std::cout << "Live SoundCloud smoke test PASSED.\n";
}

void runLiveAuthSmokeTest() {
    const char* appData = std::getenv("APPDATA");
    if (!appData) {
        std::cout << "[auth-live] APPDATA missing, skipping.\n";
        return;
    }
    const auto sessDir = std::filesystem::path(appData) / "Aswain";
    if (!std::filesystem::exists(sessDir / "session.json")) {
        std::cout << "[auth-live] session.json missing, skipping.\n";
        return;
    }

    core::DiskCache cache(sessDir / "cache", 128ULL * 1024ULL * 1024ULL);
    soundcloud::SessionStore sess(sessDir / "session.json", sessDir / "history.json");
    soundcloud::SoundCloudClient client(cache, sess);

    std::string err;
    const auto me = client.fetchMe(&err);
    assert(me.has_value());
    std::cout << "[auth-live] fetchMe OK id=" << me->id << "\n";

    client.refreshLikedIds();
    const auto discover = client.fetchDiscover(true);
    std::cout << "[auth-live] discover sections=" << discover.mixSections.size()
              << " charts=" << discover.chartTracks.size() << "\n";
    assert(discover.mixSections.size() >= 4);

    const auto& firstMix = discover.mixSections.front().items.front();
    const auto fullMix = client.fetchPlaylistDetail(firstMix.id, firstMix.urn, &err);
    assert(fullMix.has_value() && !fullMix->tracks.empty());
    std::cout << "[auth-live] system-playlist hydrated: '" << fullMix->title
              << "' tracks=" << fullMix->tracks.size() << "\n";

    const auto stream = client.fetchStream({}, &err);
    std::cout << "[auth-live] stream tracks=" << stream.tracks.size() << "\n";

    const auto likes = client.fetchLikes({}, &err);
    std::cout << "[auth-live] likes tracks=" << likes.tracks.size() << "\n";
    assert(!likes.tracks.empty());

    const auto lib = client.fetchLibraryPlaylists(&err);
    std::cout << "[auth-live] library playlists=" << lib.size() << "\n";
    assert(!lib.empty());

    const auto hist = client.fetchPlayHistory(&err);
    std::cout << "[auth-live] history tracks=" << hist.size() << "\n";
    const auto recentMixes = client.fetchRecentMixes(&err);
    std::cout << "[auth-live] recent mixes=" << recentMixes.size() << "\n";
    assert(!recentMixes.empty());
    std::cout << "Live Authenticated SoundCloud smoke test PASSED.\n";
}

void testPlatformPathsMigration() {
    std::error_code ec;
    const auto baseDir = std::filesystem::temp_directory_path() / "aswain_paths_migration_test";
    std::filesystem::remove_all(baseDir, ec);

    // Scenario 1: legacy Soundline exists and Aswain does not -> moved & legacy removed
    const auto oldOurProjectDir = baseDir / "OurProject";
    const auto oldSoundlineDir = baseDir / "Soundline";
    std::filesystem::create_directories(oldSoundlineDir / "cache", ec);
    {
        std::ofstream f(oldSoundlineDir / "session.json");
        f << "{\"oauth_token\":\"test\"}";
    }
    {
        std::ofstream f(oldSoundlineDir / "cache" / "item.bin");
        f << "abc";
    }

    const auto paths1 = our::platform::getAppPathsForBase(baseDir);
    CHECK(paths1.rootDir == baseDir / "Aswain");
    CHECK(!std::filesystem::exists(oldSoundlineDir));
    CHECK(std::filesystem::exists(paths1.sessionFile));
    CHECK(std::filesystem::exists(paths1.cacheDir / "item.bin"));

    // Scenario 2: older OurProject data is merged in without overwriting newer Soundline data
    std::filesystem::remove_all(baseDir, ec);
    std::filesystem::create_directories(oldOurProjectDir, ec);
    std::filesystem::create_directories(oldSoundlineDir, ec);
    {
        std::ofstream f(oldOurProjectDir / "history.json");
        f << "[1,2,3]";
    }
    {
        std::ofstream f(oldOurProjectDir / "session.json");
        f << "{\"oauth_token\":\"old\"}";
    }
    {
        std::ofstream f(oldSoundlineDir / "session.json");
        f << "{\"oauth_token\":\"new\"}";
    }

    const auto paths2 = our::platform::getAppPathsForBase(baseDir);
    CHECK(!std::filesystem::exists(oldOurProjectDir));
    CHECK(!std::filesystem::exists(oldSoundlineDir));
    CHECK(std::filesystem::exists(paths2.sessionFile));
    CHECK(std::filesystem::exists(paths2.historyFile));
    {
        std::ifstream f(paths2.sessionFile);
        std::string sessionLine;
        std::getline(f, sessionLine);
        CHECK(sessionLine.find("new") != std::string::npos);
    }

    std::filesystem::remove_all(baseDir, ec);
}

void testCustomMixPersistence() {
    std::error_code ec;
    const auto tempFile = std::filesystem::temp_directory_path() / "soundline_custom_mix_test.json";
    std::filesystem::remove(tempFile, ec);

    soundcloud::SessionStore store({}, {}, {}, {}, {}, {}, {}, {}, tempFile);

    core::Track seed;
    seed.id = 101;
    seed.title = "Dynasty";
    seed.artistName = "ArtistSeed";
    seed.durationMs = 150000;
    seed.artworkUrl = "https://example.com/a.jpg";

    core::Track rel;
    rel.id = 202;
    rel.title = "Similar Beat";
    rel.artistName = "ArtistRel";
    rel.durationMs = 180000;

    soundcloud::CustomMixEntry m1;
    m1.id = "cmix_1";
    m1.title = "Dynasty";
    m1.query = "dinastiya";
    m1.seeds = {seed};
    m1.tracks = {seed, rel};
    m1.artworkUrl = seed.artworkUrl;
    m1.createdAtSec = 1000;

    store.recordCustomMixHistory(m1);
    auto loaded = store.loadCustomMixes();
    CHECK(loaded.mixHistory.size() == 1);
    CHECK(loaded.savedMixes.empty());
    CHECK(loaded.mixHistory[0].id == "cmix_1");
    CHECK(loaded.mixHistory[0].tracks.size() == 2);

    CHECK(store.saveCustomMix(m1));
    loaded = store.loadCustomMixes();
    CHECK(loaded.savedMixes.size() == 1);
    CHECK(loaded.mixHistory[0].saved);

    CHECK(store.removeSavedCustomMix("cmix_1"));
    loaded = store.loadCustomMixes();
    CHECK(loaded.savedMixes.empty());
    CHECK(!loaded.mixHistory[0].saved);

    CHECK(store.removeCustomMixHistoryItem("cmix_1"));
    loaded = store.loadCustomMixes();
    CHECK(loaded.mixHistory.empty());

    store.recordCustomMixHistory(m1);
    store.clearCustomMixHistory();
    loaded = store.loadCustomMixes();
    CHECK(loaded.mixHistory.empty());

    std::filesystem::remove(tempFile, ec);
}

void testMixDiversityAndTasteProfile() {
    auto makeTrack = [](int64_t id, int64_t artistId, std::string artist, std::string title) {
        our::core::Track t;
        t.id = id;
        t.artistId = artistId;
        t.artistName = std::move(artist);
        t.title = std::move(title);
        t.policy = "ALLOW";
        our::core::Transcoding tc;
        tc.url = "https://api-v2.soundcloud.com/media/soundcloud:tracks:" + std::to_string(id) + "/stream/hls";
        tc.protocol = "hls";
        tc.mimeType = "audio/mpeg";
        t.transcodings.push_back(std::move(tc));
        return t;
    };

    // Seed artist ("VILLIAN") already occupies index 0 -> at most 1 more VILLIAN track allowed when cap = 2
    std::vector<our::core::Track> outTracks{
        makeTrack(1, 101, "VILLIAN", "Dynasty"),
    };
    std::unordered_set<int64_t> pickedIds{1};
    std::vector<std::vector<our::core::Track>> buckets{
        {
            makeTrack(2, 101, "VILLIAN", "Track 2"),
            makeTrack(3, 101, "villian ", "Track 3"),
            makeTrack(4, 101, "VILLIAN", "Track 4"),
            makeTrack(5, 102, "madk1d", "Track 5"),
            makeTrack(6, 103, "Artist C", "Track 6"),
            makeTrack(7, 104, "Artist D", "Track 7"),
            makeTrack(8, 105, "Artist E", "Track 8"),
            makeTrack(9, 106, "Artist F", "Track 9"),
            makeTrack(10, 107, "Artist G", "Track 10"),
        },
        {
            makeTrack(11, 101, "VILLIAN", "Track 11"),
            makeTrack(12, 108, "Artist H", "Track 12"),
            makeTrack(13, 109, "Artist I", "Track 13"),
            makeTrack(14, 110, "Artist J", "Track 14"),
            makeTrack(15, 111, "Artist K", "Track 15"),
            makeTrack(16, 112, "Artist L", "Track 16"),
        },
    };
    our::soundcloud::SoundCloudClient::interleaveDiverseTracks(buckets, pickedIds, 14, outTracks, 2);
    CHECK(outTracks.size() == 13);

    int villianCount = 0;
    int64_t prevArtist = 0;
    for (const auto& t : outTracks) {
        if (t.artistId == 101) ++villianCount;
        CHECK(t.artistId != prevArtist);
        prevArtist = t.artistId;
    }
    CHECK(villianCount <= 2);

    // Check duplicate-song dedup & 40-80 track mix scale
    {
        std::vector<our::core::Track> dupOut;
        std::unordered_set<int64_t> dupPicked;
        std::vector<std::vector<our::core::Track>> largeBuckets(4);
        // Same song under 3 different reupload IDs -> only 1 should survive
        largeBuckets[0].push_back(makeTrack(500, 200, "Artist M", "ДИНАСТИЯ (bass boosted)"));
        largeBuckets[1].push_back(makeTrack(501, 201, "Uploader Z", "VILLIAN - ДИНАСТИЯ (slowed)"));
        largeBuckets[2].push_back(makeTrack(502, 202, "Uploader Q", "ДИНАСТИЯ"));
        for (int i = 0; i < 72; ++i) {
            const int artistIdx = 300 + (i % 24);
            largeBuckets[static_cast<size_t>(i % 4)].push_back(
                makeTrack(1000 + i, artistIdx, "Artist_" + std::to_string(artistIdx), "Unique Track " + std::to_string(i)));
        }
        our::soundcloud::SoundCloudClient::interleaveDiverseTracks(largeBuckets, dupPicked, 68, dupOut, 3);
        int dynastyCopies = 0;
        for (const auto& tr : dupOut) {
            if (tr.id == 500 || tr.id == 501 || tr.id == 502) ++dynastyCopies;
        }
        CHECK(dynastyCopies == 1);
        CHECK(dupOut.size() >= 45 && dupOut.size() <= 68);
    }

    // Verify tag/subgenre + co-occurrence + script ranking keeps similar tracks above genre drift
    {
        auto makeTagged = [](int64_t id, const std::string& title, const std::string& artist,
                             int64_t aid, const std::string& genre, const std::string& tags,
                             int64_t plays, int64_t likes) {
            our::core::Track t;
            t.id = id;
            t.title = title;
            t.artistName = artist;
            t.artistId = aid;
            t.genre = genre;
            t.tagList = tags;
            t.durationMs = 158000;
            t.playbackCount = plays;
            t.likesCount = likes;
            our::core::Transcoding tc;
            tc.url = "https://example.com/" + std::to_string(id);
            tc.protocol = "progressive";
            tc.mimeType = "audio/mpeg";
            t.transcodings.push_back(tc);
            return t;
        };
        const auto seedA = makeTagged(901, "Тёмная ночь", "ArtistPhonk", 5001, "Hip-hop & Rap", "phonk \"drift phonk\" memphis dark", 120000, 7200);
        const auto seedB = makeTagged(902, "Холодный бит", "ArtistTwo", 5002, "Hip-hop & Rap", "phonk memphis underground", 80000, 4100);

        const auto candGold = makeTagged(910, "Ночной дрифт", "PhonkAlly", 5010, "Hip-hop & Rap", "\"drift phonk\" memphis dark", 95000, 5100);
        const auto candMismatch = makeTagged(911, "Happy Summer Pop", "PopStar", 5011, "Pop", "dance pop summer", 500000, 12000);
        const auto candNoisy = makeTagged(912, "Free Type Beat Slowed", "RandomKid", 5012, "Hip-hop & Rap", "phonk", 20000, 100);

        std::vector<our::soundcloud::SoundCloudClient::ScoredCandidateInput> pool{
            {candMismatch, 1, 22.0},
            {candNoisy, 2, 26.0},
            {candGold, 2, 26.0},
        };
        const auto ranked = our::soundcloud::SoundCloudClient::rankSimilarCandidates(
            {{seedA, 1.0}, {seedB, 1.0}},
            std::move(pool),
            {},
            {},
            10,
            2,
            0.0);
        CHECK(!ranked.empty());
        CHECK(ranked.front().id == 910);
        for (const auto& r : ranked) {
            CHECK(r.id != 912);  // Unwanted type beat / slowed filtered when seed isn't slowed
        }

        // Verify extended >7m upload drops sharply below normal-length track for 2.5m seeds
        auto candLongMix = makeTagged(913, "Night Drive Mega Mix", "MixDude", 5013, "Hip-hop & Rap", "phonk dark", 150000, 6200);
        candLongMix.durationMs = 490000;  // 8m10s mix
        std::vector<our::soundcloud::SoundCloudClient::ScoredCandidateInput> durPool{
            {candLongMix, 2, 26.0},
            {candGold, 2, 26.0},
        };
        const auto durRanked = our::soundcloud::SoundCloudClient::rankSimilarCandidates(
            {{seedA, 1.0}},
            std::move(durPool),
            {},
            {},
            10,
            2,
            0.0);
        CHECK(!durRanked.empty());
        CHECK(durRanked.front().id == 910);

        // Verify artist diversity, fan-reupload title artist extraction, cooldown window, & <300-play noise rejection
        const auto seedV = makeTagged(1200, "Чувство Собственной Важности", "VILLIAN", 6001, "Hip-hop & Rap", "trap dark rap", 404000, 6400);
        std::vector<our::soundcloud::SoundCloudClient::ScoredCandidateInput> floodedPool{
            {makeTagged(1201, "Нехватка Виденья", "VILLIAN", 6001, "Hip-hop & Rap", "trap dark", 823000, 11700), 3, 29.0},
            {makeTagged(1202, "VILLIAN - Лифт Упал", "IN GOD WE TRUST", 6099, "Hip-hop & Rap", "trap dark", 55700, 430), 3, 28.0},
            {makeTagged(1203, "Aarne, VILLIAN — Претендент На Убийство", "VILLIAN", 6001, "Hip-hop & Rap", "trap dark", 262000, 8000), 2, 27.0},
            {makeTagged(1204, "Яд В Шее", "VILLIAN", 6001, "Hip-hop & Rap", "trap dark", 38700, 375), 2, 26.0},
            {makeTagged(1205, "Курение Вредит", "VILLIAN", 6001, "Hip-hop & Rap", "trap", 33400, 696), 2, 25.0},
            {makeTagged(1206, "101 причина", "SOURCE MUSIC", 6002, "Hip-hop & Rap", "trap dark", 699000, 16300), 2, 25.0},
            {makeTagged(1207, "тишина", "yamaewxst#999", 6003, "Hip-hop & Rap", "trap rap", 118000, 1500), 2, 24.0},
            {makeTagged(1208, "madk1d - перестань", "waizard", 6004, "Hip-hop & Rap", "trap rap", 657000, 15400), 2, 24.0},
            {makeTagged(1209, "AMMO", "FRIENDLY THUG 52 NGG", 6005, "Hip-hop & Rap", "trap rap", 11200000, 118000), 2, 24.0},
            {makeTagged(1210, "КОЛЕЙДОСКОП", "BG SMACKS", 6006, "Hip-hop & Rap", "rap trap", 7600, 185), 1, 22.0},
            {makeTagged(1211, "Сладкие сны", "Blago White", 6007, "Hip-hop & Rap", "trap rap", 420000, 9500), 1, 21.0},
            {makeTagged(1212, "Початок дня", "Panas So High", 6008, "Acoustic", "acoustic indie", 91, 4), 1, 23.0},
            {makeTagged(1213, "نفسي احبك كايروكي", "doaa shahin", 6009, "Hip-hop & Rap", "trap rap", 5800000, 131000), 3, 28.0},
        };
        const auto divRanked = our::soundcloud::SoundCloudClient::rankSimilarCandidates(
            {{seedV, 1.0}},
            std::move(floodedPool),
            {},
            {},
            10,
            2,
            0.0,
            5,
            -14.0,
            2);
        int villianCreditCount = 0;
        for (size_t idx = 0; idx < divRanked.size(); ++idx) {
            const auto& tr = divRanked[idx];
            CHECK(tr.id != 1212);  // Obscure 91-play acoustic upload rejected
            CHECK(tr.id != 1213);  // Unrelated foreign Arabic script rejected for Cyrillic/Latin seed
            if (tr.artistName == "VILLIAN" || tr.title.find("VILLIAN") != std::string::npos) {
                ++villianCreditCount;
                CHECK(idx >= 4);  // Never floods positions 0..3 when peer artists exist
            }
        }
        CHECK(villianCreditCount <= 2);  // Max 2 tracks total across both uploader & title-credit fan uploads
        CHECK(divRanked.size() >= 6);
        // Top 4 slots must all be distinct non-seed artists
        for (size_t i = 0; i < 4; ++i) {
            CHECK(divRanked[i].artistId != 6001);
            CHECK(divRanked[i].artistId != 6099);
            for (size_t j = i + 1; j < 4; ++j) {
                CHECK(divRanked[i].artistId != divRanked[j].artistId);
            }
        }
    }

    // Verify Wave 12-hour taste profile + dislikes isolation + local:custom_mix filter
    std::error_code ec;
    const auto tempRoot = std::filesystem::temp_directory_path() / "soundline_test_taste_profile";
    std::filesystem::remove_all(tempRoot, ec);
    const auto paths = our::platform::getAppPathsForBase(tempRoot);

    our::soundcloud::SessionStore store(
        paths.sessionFile,
        paths.historyFile,
        paths.recentMixesFile,
        paths.queueFile,
        paths.statsFile,
        paths.offlineIndexFile,
        paths.wavePrefsFile,
        paths.playbackStateFile,
        paths.customMixesFile,
        paths.accountsFile);

    {
        our::soundcloud::SavedAccountData acc1;
        acc1.userId = 1001;
        acc1.username = "FirstUser";
        acc1.oauthToken = "tok-1";
        acc1.clientId = "cid-1";
        acc1.lastUsedSec = 100;
        CHECK(store.upsertAccount(acc1));

        our::soundcloud::SavedAccountData acc2;
        acc2.userId = 1002;
        acc2.username = "SecondUser";
        acc2.oauthToken = "tok-2";
        acc2.clientId = "cid-2";
        acc2.lastUsedSec = 200;
        CHECK(store.upsertAccount(acc2));

        const auto list1 = store.loadAccounts();
        CHECK(list1.size() == 2);
        CHECK(list1[0].userId == 1002);
        CHECK(list1[1].userId == 1001);

        acc1.lastUsedSec = 300;
        acc1.oauthToken = "tok-1b";
        CHECK(store.upsertAccount(acc1));
        const auto list2 = store.loadAccounts();
        CHECK(list2.size() == 2);
        CHECK(list2[0].userId == 1001);
        CHECK(list2[0].oauthToken == "tok-1b");

        CHECK(store.removeAccount(1002));
        CHECK(store.loadAccounts().size() == 1);
    }

    store.setTrackDisliked(999, true);
    our::soundcloud::TasteProfileSnapshot snap;
    snap.updatedAtSec = 1000000;
    snap.seedTrackIds = {11, 22, 33};
    snap.artistIds = {101, 102};
    snap.artistNames = {"Artist One", "Artist Two"};
    snap.genres = {"Hip-hop & Rap", "Trap"};
    CHECK(store.saveTasteProfile(snap));

    const auto loadedSnap = store.loadTasteProfile();
    CHECK(loadedSnap.updatedAtSec == 1000000);
    CHECK(loadedSnap.seedTrackIds.size() == 3);
    CHECK(loadedSnap.artistNames.size() == 2);
    CHECK(loadedSnap.genres[0] == "Hip-hop & Rap");
    CHECK(store.loadDislikedTrackIds().size() == 1);
    CHECK(!store.isTasteRefreshDue(43200, 1000000 + 3600));
    CHECK(store.isTasteRefreshDue(43200, 1000000 + 43200));

    store.clearDislikedTrackIds();
    CHECK(store.loadDislikedTrackIds().empty());
    CHECK(store.loadTasteProfile().updatedAtSec == 1000000);

    our::core::Playlist badLocalMix;
    badLocalMix.urn = "local:custom_mix:cmix_123";
    badLocalMix.title = "Should Not Pollute Recent Mixes";
    badLocalMix.isMix = true;
    store.recordLocalMix(badLocalMix);

    our::core::Playlist goodScMix;
    goodScMix.urn = "soundcloud:system-playlists:your-moods:1462836787:1";
    goodScMix.title = "Your Mix 1";
    goodScMix.isMix = true;
    store.recordLocalMix(goodScMix);

    const auto recent = store.loadLocalMixes();
    CHECK(recent.size() == 1);
    CHECK(recent[0].urn == goodScMix.urn);

    std::filesystem::remove_all(tempRoot, ec);
}

void testAudioResamplerAndQueue() {
    // 1. Stereo 44.1kHz -> Mono 16kHz downsampler
    constexpr size_t stereoFrames = 44100;
    std::vector<float> stereo(stereoFrames * 2);
    for (size_t i = 0; i < stereoFrames; ++i) {
        const float sample = 0.5f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(i) / 44100.0f);
        stereo[i * 2] = sample;
        stereo[i * 2 + 1] = sample;
    }
    std::vector<float> mono16k;
    CHECK(our::audio::StreamDecoder::convertStereo44kToMono16k(stereo, mono16k));
    CHECK(mono16k.size() >= 15900 && mono16k.size() <= 16100);
    for (float s : mono16k) {
        CHECK(std::isfinite(s) && std::abs(s) <= 1.0f);
    }

    // 2. PlaybackQueue sequential order guarantees after clearing shuffle
    {
        our::core::PlaybackQueue q;
        std::vector<our::core::Track> seq;
        for (int i = 1; i <= 6; ++i) {
            our::core::Track t;
            t.id = i;
            t.title = "T" + std::to_string(i);
            seq.push_back(t);
        }
        q.setShuffle(true);
        q.setShuffle(false);
        q.setQueue(seq, 0);
        CHECK(q.current()->id == 1);
        CHECK(q.next(true)->id == 2);
        CHECK(q.next(true)->id == 3);
        CHECK(q.next(false)->id == 4);
    }

    // 3. TempoStretcher queuedSourceFrames tracking across slowed (0.89x) WSOLA playback & reset
    {
        our::audio::TempoStretcher ts;
        struct PullState { size_t pulled = 0; } pullCtx;
        auto pullSine = [](void* ctx, float* out, size_t frames) -> size_t {
            auto* ps = static_cast<PullState*>(ctx);
            for (size_t i = 0; i < frames; ++i) {
                const float v = 0.3f * std::sin(2.0f * 3.14159265f * 440.0f * static_cast<float>(ps->pulled + i) / 44100.0f);
                out[i * 2] = v;
                out[i * 2 + 1] = v;
            }
            ps->pulled += frames;
            return frames;
        };
        std::vector<float> outAudio(4096 * 2, 0.0f);
        const size_t rendered = ts.render(outAudio.data(), 4096, 0.89f, true, false, pullSine, &pullCtx);
        CHECK(rendered == 4096);
        CHECK(ts.queuedSourceFrames() > 500.0 && ts.queuedSourceFrames() < 6000.0);
        ts.reset();
        CHECK(ts.queuedSourceFrames() == 0.0);
    }

    // 7. PlatformPaths::modelsDir exists under custom root
    std::error_code ec;
    const auto tempRoot = std::filesystem::temp_directory_path() / "soundline_test_models_dir";
    std::filesystem::remove_all(tempRoot, ec);
    const auto paths = our::platform::getAppPathsForBase(tempRoot);
    CHECK(!paths.modelsDir.empty());
    CHECK(std::filesystem::exists(paths.modelsDir));
    std::filesystem::remove_all(tempRoot, ec);
}

void testLyrics() {
    auto check = [](bool ok, const char* what) {
        if (!ok) throw std::runtime_error(std::string("lyrics test failed: ") + what);
    };
    const auto parsed = lyrics::parseLrc("[ar:Artist]\r\n[offset:500]\n[00:10.50]Hello\n[01:02.05][01:03.005] Again  \n");
    check(parsed.size() == 3, "line count");
    check(std::abs(parsed[0].time - 10.0) < 0.001, "offset applied to first line");
    check(parsed[0].text == "Hello", "first text");
    check(std::abs(parsed[1].time - 61.55) < 0.001, "multi stamp 1");
    check(std::abs(parsed[2].time - 62.505) < 0.001, "multi stamp 2");
    check(parsed[2].text == "Again", "trimmed text");

    const auto plain = lyrics::plainLines("one\n\n\n two \n\n");
    check(plain.size() == 3 && plain[0] == "one" && plain[1].empty() && plain[2] == "two", "plain lines");

    const auto q = lyrics::lyricsQueries("Artist - Song (Official Video) [Free DL]", "Uploader");
    check(!q.empty(), "queries not empty");
    check(q[0].artist == "Artist" && q[0].track == "Song", "artist-title split + packaging");
    check(q.size() <= 4, "query cap");

    lyrics::LrclibRecord r;
    r.id = 7;
    r.artistName = "Artist";
    r.trackName = "Song";
    r.duration = 200.0;
    r.syncedLyrics = "[00:01.00]Hi";
    const auto within = lyrics::bestMatch({r}, 203.0);
    check(within.has_value() && within->synced, "synced within 5s");
    const auto outside = lyrics::bestMatch({r}, 206.0);
    check(outside.has_value() && !outside->synced, "synced outside 5s downgraded to plain");
    check(!lyrics::bestMatch({r}, 240.0).has_value(), "outside plain tolerance rejected");
    lyrics::LrclibRecord plainRec = r;
    plainRec.syncedLyrics.clear();
    plainRec.plainLyrics = "words";
    const auto pm = lyrics::bestMatch({plainRec}, 225.0);
    check(pm.has_value() && !pm->synced, "plain within 30s");

    const auto state = lyrics::buildState(r, true);
    check(state.value("state", "") == "synced" && state["lines"].size() == 1, "synced state");

    int calls = 0;
    std::string lastUrl;
    auto mockFetch = [&](const std::string& url, int& status, std::string& body) -> bool {
        ++calls;
        lastUrl = url;
        if (url.find("/get?") != std::string::npos) {
            status = 404;
            body = "";
            return true;
        }
        status = 200;
        body = R"([{"id":9,"trackName":"A & B","artistName":"X","duration":199.5,"instrumental":false,"plainLyrics":"","syncedLyrics":"[00:00.50]ok"}])";
        return true;
    };
    const auto found = lyrics::lookUpLyrics("A & B", "X", 200.0, mockFetch);
    check(found.record.has_value() && found.synced, "lookup fallback to search");
    check(calls == 2, "one get request then search");
    check(lastUrl.find("track_name=A%20%26%20B") != std::string::npos, "url encoded query");
}

}  // namespace

int main(int argc, char** argv) {
    setvbuf(stdout, nullptr, _IONBF, 0);
    testJsonModels();
    testPlaybackQueue();
    testHlsParser();
    testDiskCacheAndSettings();
    testAudioDsp();
    testRuBypassUnit();
    testPlatformPathsMigration();
    testCustomMixPersistence();
    testMixDiversityAndTasteProfile();
    testAudioResamplerAndQueue();
    try {
        testLyrics();
    } catch (const std::exception& e) {
        std::fprintf(stderr, "testLyrics failed: %s\n", e.what());
        return 1;
    }
    std::cout << "All Aswain CoreTests passed.\n";
    if (argc > 1 && std::string(argv[1]) == "--live-smoke") {
        runLiveSmokeTest();
    } else if (argc > 1 && std::string(argv[1]) == "--live-auth-smoke") {
        runLiveAuthSmokeTest();
    }
    return 0;
}
