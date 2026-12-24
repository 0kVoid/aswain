#pragma once

#include "audio/AudioDsp.hpp"
#include "audio/AudioTypes.hpp"
#include "audio/StreamDecoder.hpp"
#include "audio/TempoStretcher.hpp"

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <string>
#include <vector>

struct ma_context;
struct ma_device;

namespace our::audio {

class AudioEngine {
public:
    using StreamRefreshCallback = StreamDecoder::RefreshStreamCallback;
    using EndedCallback = std::function<void()>;
    using CrossfadeNeededCallback = std::function<void()>;

    explicit AudioEngine(soundcloud::HttpClient& http);
    ~AudioEngine();

    AudioEngine(const AudioEngine&) = delete;
    AudioEngine& operator=(const AudioEngine&) = delete;

    void setOnTrackEnded(EndedCallback cb);
    void setOnCrossfadeNeeded(CrossfadeNeededCallback cb);

    [[nodiscard]] std::vector<AudioDeviceInfo> enumerateDevices() const;
    bool setOutputDevice(const std::string& deviceId);
    [[nodiscard]] std::string currentDeviceId() const;

    void play(
        const soundcloud::ResolvedStream& stream,
        double durationSec,
        StreamRefreshCallback refreshCb = {});
    void crossfadeTo(
        const soundcloud::ResolvedStream& stream,
        double durationSec,
        StreamRefreshCallback refreshCb = {});
    void pause();
    void resume();
    void stop();
    void seek(double seconds);

    void setVolume(float volume);  // 0.0 .. 1.0
    [[nodiscard]] float volume() const;
    void setMuted(bool muted);
    [[nodiscard]] bool muted() const;

    void setBoostPercent(int percent);  // 0 .. 600
    [[nodiscard]] int boostPercent() const;
    void setEqPreset(EqPreset preset);
    [[nodiscard]] EqPreset eqPreset() const;
    void setEqBandsDb(const std::array<float, AudioDsp::kNumBands>& bandsDb, bool markCustom = true);
    [[nodiscard]] std::array<float, AudioDsp::kNumBands> eqBandsDb() const;

    void setPlaybackSpeed(float speed);  // 0.50 .. 1.50
    [[nodiscard]] float playbackSpeed() const;
    void setPreservePitch(bool preserve);
    [[nodiscard]] bool preservePitch() const;
    void setReverbPercent(int percent);  // 0 .. 100
    [[nodiscard]] int reverbPercent() const;
    void setNormalizeVolume(bool enabled);
    [[nodiscard]] bool normalizeVolume() const;
    void setCrossfadeSeconds(int seconds);  // 0 .. 8
    [[nodiscard]] int crossfadeSeconds() const;

    [[nodiscard]] std::array<float, AudioDsp::kSpectrumBins> spectrumBands();
    [[nodiscard]] PlaybackProgress progress();

    // Dual-deck live DJ mixer studio mode
    void setDjMode(bool enabled);
    [[nodiscard]] bool isDjMode() const;
    void djLoadDeck(
        int deckIdx,
        const soundcloud::ResolvedStream& stream,
        double durationSec,
        StreamRefreshCallback refreshCb = {},
        bool autoPlay = false);
    void djSetDeckPlaying(int deckIdx, bool playing);
    void djSeekDeck(int deckIdx, double seconds);
    void djSetDeckCue(int deckIdx, double cueSec);
    void djJumpCue(int deckIdx, bool playImmediately = false);
    void djSetDeckTempo(int deckIdx, float tempoRatio, bool preservePitch);
    void djSetDeckNudge(int deckIdx, float nudgeRatio);
    void djSetDeckMixer(
        int deckIdx,
        float fader,
        float trim,
        float lowDb,
        float midDb,
        float highDb,
        float filterNorm);
    void djSetCrossfader(float crossfader, bool sharpCut);
    void djStopDeck(int deckIdx);
    [[nodiscard]] DjMixerProgress djProgress() const;

private:
    struct DjFilterBiquad {
        double b0 = 1.0, b1 = 0.0, b2 = 0.0, a1 = 0.0, a2 = 0.0;
        double z1L = 0.0, z2L = 0.0, z1R = 0.0, z2R = 0.0;
        void resetState() noexcept { z1L = z2L = z1R = z2R = 0.0; }
        void processFrame(double& l, double& r) noexcept {
            const double oL = b0 * l + z1L;
            z1L = b1 * l - a1 * oL + z2L;
            z2L = b2 * l - a2 * oL;
            l = oL;
            const double oR = b0 * r + z1R;
            z1R = b1 * r - a1 * oR + z2R;
            z2R = b2 * r - a2 * oR;
            r = oR;
        }
    };

    struct DjChannelDsp {
        std::atomic<bool> loaded{false};
        std::atomic<bool> playing{false};
        std::atomic<bool> preservePitch{true};
        std::atomic<float> tempoRatio{1.0f};
        std::atomic<float> nudgeRatio{1.0f};
        std::atomic<float> fader{1.0f};
        std::atomic<float> trim{1.0f};
        std::atomic<float> lowDb{0.0f};
        std::atomic<float> midDb{0.0f};
        std::atomic<float> highDb{0.0f};
        std::atomic<float> filterNorm{0.0f};
        std::atomic<double> cueSec{0.0};
        std::atomic<float> meterPeak{0.0f};

        std::mutex dspMutex;
        bool bypassEq = true;
        bool bypassFilter = true;
        DjFilterBiquad eqLow{};
        DjFilterBiquad eqMid{};
        DjFilterBiquad eqHigh{};
        DjFilterBiquad sweepFilter{};
        float killGainLow = 1.0f;
        float killGainMid = 1.0f;
        float killGainHigh = 1.0f;
        float lastLow = 0.0f, lastMid = 0.0f, lastHigh = 0.0f, lastFilt = 0.0f;
        float smoothedGain = 1.0f;

        void reset() noexcept {
            std::scoped_lock lk(dspMutex);
            eqLow.resetState();
            eqMid.resetState();
            eqHigh.resetState();
            sweepFilter.resetState();
            smoothedGain = 1.0f;
            meterPeak.store(0.0f, std::memory_order_relaxed);
        }
    };

    void updateDjChannelCoeffsLocked(DjChannelDsp& ch);
    static void processDjChannelStereo(DjChannelDsp& ch, float* interleaved, size_t frameCount, float channelMixGain);
    struct Deck {
        explicit Deck(soundcloud::HttpClient& http)
            : decoder(http) {}

        StreamDecoder decoder;
        TempoStretcher stretcher;
        std::atomic<bool> endNotified{false};
        std::atomic<bool> crossfadeNotified{false};
        std::atomic<bool> flushResampler{false};

        void resetResampler() noexcept {
            stretcher.reset();
            flushResampler.store(false, std::memory_order_release);
        }
    };

    static void dataCallback(ma_device* pDevice, void* pOutput, const void* pInput, uint32_t frameCount);
    static void notificationCallback(const void* pNotification);
    static size_t readDeckResampled(Deck& deck, float* out, size_t frameCount, float speed, bool preservePitch);

    bool openDeviceLocked(const std::string& deviceId);
    void closeDeviceLocked();
    void handleDeviceStopped();
    void ensureDeviceRunningLocked();

    soundcloud::HttpClient& http_;
    std::array<Deck, 2> decks_;
    mutable std::mutex mixMutex_;
    int activeDeck_ = -1;
    int fadingDeck_ = -1;
    size_t fadeSamplesTotal_ = 0;
    size_t fadeSamplesDone_ = 0;
    std::atomic<int> pendingStopDeck_{-1};

    AudioDsp dsp_;

    std::unique_ptr<ma_context> context_;
    std::unique_ptr<ma_device> device_;
    mutable std::mutex deviceMutex_;

    std::string selectedDeviceId_;
    std::atomic<bool> deviceReady_{false};
    std::atomic<uint32_t> deviceBufferFrames_{0};
    std::atomic<bool> userPaused_{false};
    std::atomic<bool> deviceRestartNeeded_{false};
    std::atomic<float> volume_{0.85f};
    std::atomic<bool> muted_{false};
    std::atomic<float> playbackSpeed_{1.0f};
    std::atomic<bool> preservePitch_{true};
    std::atomic<int> crossfadeSeconds_{0};

    std::atomic<bool> djMode_{false};
    std::atomic<float> djCrossfader_{0.5f};
    std::atomic<bool> djSharpCut_{false};
    mutable std::array<DjChannelDsp, 2> djChannels_{};

    std::mutex cbMutex_;
    EndedCallback onEnded_;
    CrossfadeNeededCallback onCrossfadeNeeded_;
};

}  // namespace our::audio
